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

// HUBP (surface format and crossbar, tiling per generation, DCC, pitch, viewport, VMID, the DCN 1.0 VM copy, flips and their register
// order, blanking per generation, MALL, the cursor and its DPP mirror, the synthesised cursor instances: DisplayCore.md 5.2, 7.2 step
// 8.4, 9.1 to 9.4, 12.4) against register models.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubp.hpp"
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
using F = AmdDisplaySurfaceFormat;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayHubp hubp;
  explicit Rig(AmdDisplayIdentity id)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), hubp(map, time, id.version) {}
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
};

AmdDisplaySurface plane(F format) {
  AmdDisplaySurface s;
  s.format = format;
  s.pitch = 1920;
  s.viewport = {0, 0, 1920, 1080};
  return s;
}

void test_formats() {
  CHECK(amd_display_format_info(F::Argb8888).code == 8 && !amd_display_format_info(F::Argb8888).abgr);
  CHECK(amd_display_format_info(F::Abgr8888).code == 8 && amd_display_format_info(F::Abgr8888).abgr);
  CHECK(amd_display_format_info(F::Abgr16161616Float).code == 24 && amd_display_format_info(F::Abgr16161616Float).floating);
  CHECK(amd_display_format_info(F::Nv12).code == 65 && amd_display_format_info(F::Nv12).video);
  CHECK(amd_display_format_info(F::P010).code == 67 && amd_display_format_info(F::P010CrCb).code == 66);
  CHECK(amd_display_format_info(F::RgbeAlpha).code == 116 && amd_display_format_info(F::RgbeAlpha).alpha_plane);
  CHECK(amd_display_format_info(F::Bgr101111Float).code == 119 && amd_display_format_info(F::Rgb565).bytes_per_pixel == 2);
  CHECK(amd_display_format_info(F::Count).bytes_per_pixel == 0);
}

void test_program_dcn2() {
  Rig rig(ip(2, 0, 0));
  AmdDisplaySurface s = plane(F::Abgr2101010);
  s.rotation = 2;
  s.h_mirror = true;
  s.vmid = 5;
  s.tiling = {25, false, true, true, 2, 0, 1, 2, 1, 3, 0};
  s.dcc.enable = true;
  s.dcc.independent_64b = true;
  s.meta_pitch = 2048;
  CHECK(rig.hubp.program(3, 2, s) == S::Ok);
  CHECK(rig.get(Fd::DchubpCntl_HubpVtgSel, 3) == 2);
  CHECK(rig.get(Fd::DcsurfSurfaceConfig_SurfacePixelFormat, 3) == 10 && rig.get(Fd::DcsurfSurfaceConfig_RotationAngle, 3) == 2);
  CHECK(rig.get(Fd::DcsurfSurfaceConfig_HMirrorEn, 3) == 1);
  // ABGR order: CB_B = 3, CR_R = 2.
  CHECK(rig.get(Fd::HubpretControl_CrossbarSrcCbB, 3) == 3 && rig.get(Fd::HubpretControl_CrossbarSrcCrR, 3) == 2);
  CHECK(rig.get(Fd::DcsurfTilingConfig_SwMode, 3) == 25 && rig.get(Fd::DcsurfTilingConfig_RbAligned, 3) == 1);
  CHECK(rig.get(Fd::DcsurfTilingConfig_PipeAligned, 3) == 1 && rig.get(Fd::DcsurfAddrConfig_NumPipes, 3) == 2);
  CHECK(rig.get(Fd::DcsurfAddrConfig_NumSe, 3) == 2 && rig.get(Fd::DcsurfAddrConfig_NumRbPerSe, 3) == 1);
  CHECK(rig.get(Fd::DcsurfAddrConfig_MaxCompressedFrags, 3) == 3 && rig.get(Fd::DcsurfAddrConfig_PipeInterleave, 3) == 1);
  CHECK(rig.get(Fd::DcsurfSurfaceControl_PrimarySurfaceDccEn, 3) == 1 && rig.get(Fd::DcsurfSurfaceControl_PrimarySurfaceDccInd64bBlk, 3) == 1);
  CHECK(rig.get(Fd::DcsurfSurfacePitch_Pitch, 3) == 1919 && rig.get(Fd::DcsurfSurfacePitch_MetaPitch, 3) == 2047);
  CHECK(rig.get(Fd::DcsurfPriViewportDimension_PriViewportWidth, 3) == 1920 && rig.get(Fd::DcsurfPriViewportDimension_PriViewportHeight, 3) == 1080);
  CHECK(rig.get(Fd::VmidSettings0_Vmid, 3) == 5);
  // ARGB order.
  CHECK(rig.hubp.program(0, 0, plane(F::Argb8888)) == S::Ok);
  CHECK(rig.get(Fd::HubpretControl_CrossbarSrcCbB, 0) == 2 && rig.get(Fd::HubpretControl_CrossbarSrcCrR, 0) == 3);

  // Two-plane video: chroma pitch and viewport.
  AmdDisplaySurface v = plane(F::Nv12);
  v.pitch_c = 960;
  v.viewport_c = {0, 0, 960, 540};
  CHECK(rig.hubp.program(1, 1, v) == S::Ok);
  CHECK(rig.get(Fd::DcsurfSurfacePitchC_PitchC, 1) == 959 && rig.get(Fd::DcsurfPriViewportDimensionC_PriViewportHeightC, 1) == 540);
  v.pitch_c = 0;
  CHECK(rig.hubp.program(1, 1, v) == S::BadArgument);

  // Failures: zero pitch, rotation 4, an OTG outside VTG_SEL, a DCN 3 DCC setting, a NUM_PKRS (DCN 3 only).
  AmdDisplaySurface bad = plane(F::Argb8888);
  bad.pitch = 0;
  CHECK(rig.hubp.program(0, 0, bad) == S::BadArgument);
  bad = plane(F::Argb8888);
  bad.rotation = 4;
  CHECK(rig.hubp.program(0, 0, bad) == S::BadArgument);
  CHECK(rig.hubp.program(0, 99, plane(F::Argb8888)) == S::BadArgument);
  bad = plane(F::Argb8888);
  bad.dcc.ind_blk = 1;
  CHECK(rig.hubp.program(0, 0, bad) == S::NotSupported);
  bad = plane(F::Argb8888);
  bad.tiling.num_pkrs = 2;
  CHECK(rig.hubp.program(0, 0, bad) == S::NotSupported);
  bad = plane(F::Argb8888);
  bad.format = F::Count;
  CHECK(rig.hubp.program(0, 0, bad) == S::BadArgument);
  // A pipe the version does not have.
  CHECK(rig.hubp.program(40, 0, plane(F::Argb8888)) == S::MissingRegister);

  // 9.3 / section 16 scan-out DCC on Navi 1x: never independent 128-byte blocks; above 2560 pixels independent 64-byte blocks with a
  // 64-byte largest block; 32 bits per pixel only. Refused before anything is written.
  AmdDisplaySurface d = plane(F::Argb8888);
  d.dcc.enable = true;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn20, d) == S::Ok);
  d.dcc.independent_128b = true;
  rig.mmio.clear_log();
  CHECK(rig.hubp.program(0, 0, d) == S::NotSupported && rig.mmio.writes().empty());
  d.dcc.independent_128b = false;
  d.dcc.surface_width = 3840;
  CHECK(rig.hubp.program(0, 0, d) == S::NotSupported && rig.mmio.writes().empty());
  d.dcc.independent_64b = true;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn20, d) == S::Ok);
  d.dcc.max_compressed_block = 128;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn20, d) == S::NotSupported);
  d.dcc.max_compressed_block = 64;
  d.dcc.surface_width = 0;
  d.viewport.height = 2561;
  d.dcc.independent_64b = false;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn20, d) == S::NotSupported);
  // GFX9 parts (DCN 1.x, DCN 2.1 Renoir): independent 64-byte blocks at every size; 128-byte blocks are not a GFX9 setting.
  AmdDisplaySurface g = plane(F::Argb8888);
  g.dcc.enable = true;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn10, g) == S::NotSupported);
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn21, g) == S::NotSupported);
  g.dcc.independent_64b = true;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn10, g) == S::Ok && amd_display_dcc_displayable(AmdDisplayVersion::Dcn21, g) == S::Ok);
  // GFX10.3 and later (DCN 3+): above 2560 pixels IND_BLK 1 or 3 with a 64-byte largest block; 128-byte blocks are fine below that.
  AmdDisplaySurface n = plane(F::Argb8888);
  n.dcc.enable = true;
  n.dcc.ind_blk = 2;
  n.dcc.independent_128b = true;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn30, n) == S::Ok);
  n.dcc.surface_width = 3840;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn30, n) == S::NotSupported);
  n.dcc.ind_blk = 3;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn32, n) == S::Ok);
  n.dcc.ind_blk = 1;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn401, n) == S::Ok);
  n.dcc.independent_64b = true;   // the DCN 1/2 setting does not count from DCN 3
  n.dcc.ind_blk = 0;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn35, n) == S::NotSupported);
  // 64 bits per pixel: never displayable with DCC; without DCC every surface is.
  g.format = F::Argb16161616Float;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn30, g) == S::NotSupported);
  g.dcc.enable = false;
  CHECK(amd_display_dcc_displayable(AmdDisplayVersion::Dcn10, g) == S::Ok);
}

void test_program_dcn3_and_dcn4() {
  {
    Rig rig(ip(3, 0, 0));
    AmdDisplaySurface s = plane(F::Argb8888);
    s.tiling.sw_mode = 27;
    s.tiling.num_pkrs = 3;
    s.tiling.num_pipes = 4;
    s.dcc.enable = true;
    s.dcc.ind_blk = 2;
    s.dcc.ind_blk_c = 1;
    CHECK(rig.hubp.program(0, 0, s) == S::Ok);
    CHECK(rig.get(Fd::DcsurfAddrConfig_NumPkrs) == 3 && rig.get(Fd::DcsurfAddrConfig_NumPipes) == 4);
    CHECK(rig.get(Fd::DcsurfSurfaceControl_PrimarySurfaceDccIndBlk) == 2 && rig.get(Fd::DcsurfSurfaceControl_PrimarySurfaceDccIndBlkC) == 1);
    s.tiling.rb_aligned = true;   // gone from DCN 3: refused before anything is written
    rig.mmio.clear_log();
    CHECK(rig.hubp.program(0, 0, s) == S::NotSupported && rig.mmio.writes().empty());
    CHECK(rig.hubp.set_tiling(0, s.tiling) == S::NotSupported && rig.mmio.writes().empty());
    s.tiling.rb_aligned = false;
    s.dcc.independent_64b = true;
    CHECK(rig.hubp.program(0, 0, s) == S::NotSupported);
    s.dcc.independent_64b = false;
    s.dcc.ind_blk = 4;
    CHECK(rig.hubp.program(0, 0, s) == S::BadArgument);
  }
  {
    // DCN 4.x: only SW_MODE; DCSURF_ADDR_CONFIG is never written.
    Rig rig(ip(4, 0, 1));
    AmdDisplayTiling t;
    t.sw_mode = 3;
    t.num_pipes = 5;
    CHECK(rig.hubp.set_tiling(1, t) == S::Ok);
    CHECK(rig.get(Fd::DcsurfTilingConfig_SwMode, 1) == 3);
    CHECK(rig.mmio.writes_to(rig.at(R::DcsurfAddrConfig, 1)).empty());
    CHECK(rig.mmio.writes().size() == 1);
  }
}

void test_vm_dcn1() {
  Rig rig(ip(1, 0, 0));
  AmdDisplayHubpVm vm;
  vm.aperture_default = 0x1'2345'6789ull;
  vm.aperture_low = 0x100;
  vm.aperture_high = 0x2'0000'0000ull;
  vm.context0_base = 0xABCDEull;
  vm.context0_start = 0;
  vm.context0_end = 0xF'FFFF'FFFFull;
  vm.context0_fault_default = 0x55;
  vm.context0_fault_system = true;
  CHECK(rig.hubp.set_vm_dcn1(2, vm) == S::Ok);
  CHECK(rig.get(Fd::HubpVmSystemApertureDefaultAddrMsb_McVmSystemApertureDefaultAddrMsb, 2) == 1);
  CHECK(rig.get(Fd::HubpVmSystemApertureDefaultAddrMsb_McVmSystemApertureDefaultSystem, 2) == 1);
  CHECK(rig.reg(R::HubpVmSystemApertureDefaultAddrLsb, 2) == 0x23456789u);
  CHECK(rig.reg(R::HubpVmSystemApertureLowAddrLsb, 2) == 0x100 && rig.get(Fd::HubpVmSystemApertureHighAddrMsb_McVmSystemApertureHighAddrMsb, 2) == 2);
  CHECK(rig.reg(R::HubpVmContext0PageTableBaseAddrLsb, 2) == 0xABCDE && rig.reg(R::HubpVmContext0PageTableEndAddrLsb, 2) == 0xFFFFFFFFu);
  CHECK(rig.get(Fd::HubpVmContext0PageTableEndAddrMsb_VmContext0PageTableEndAddrMsb, 2) == 0xF);
  CHECK(rig.get(Fd::HubpVmContext0FaultDefaultAddrMsb_VmContext0ProtectionFaultDefaultSystem, 2) == 1);
  CHECK(rig.get(Fd::HubpVmMxL1TlbCntl_EnableL1Tlb, 2) == 1 && rig.get(Fd::HubpVmMxL1TlbCntl_SystemAccessMode, 2) == 3);
  // The TLB is enabled last.
  CHECK(rig.mmio.writes().back().offset == rig.at(R::HubpVmMxL1TlbCntl, 2));
  // A page number wider than the MSB field: nothing is written.
  rig.mmio.clear_log();
  vm.context0_end = ~0ull;
  CHECK(rig.hubp.set_vm_dcn1(2, vm) == S::BadArgument && rig.mmio.writes().empty());
  Rig rig2(ip(2, 0, 0));
  CHECK(rig2.hubp.set_vm_dcn1(0, AmdDisplayHubpVm{}) == S::NotSupported);
}

void test_flip() {
  Rig rig(ip(3, 0, 0));
  AmdDisplayPlaneAddress a;
  a.luma = 0x12'3456'7800ull;
  a.chroma = 0x12'0000'0100ull;
  a.meta = 0x13'0000'0000ull;
  a.meta_c = 0x13'0000'1000ull;
  CHECK(rig.hubp.flip(1, a, true) == S::Ok);
  CHECK(rig.get(Fd::DcsurfFlipControl_SurfaceFlipType, 1) == 1);
  CHECK(rig.reg(R::DcsurfPrimarySurfaceAddress, 1) == 0x34567800u && rig.reg(R::DcsurfPrimarySurfaceAddressHigh, 1) == 0x12);
  CHECK(rig.reg(R::DcsurfPrimarySurfaceAddressC, 1) == 0x100 && rig.reg(R::DcsurfPrimaryMetaSurfaceAddressHighC, 1) == 0x13);
  // 12.4 step 5 order: flip type, meta (high, low; chroma then luma), surface chroma, then luma high and luma low last.
  CHECK(rig.mmio.wrote_in_order({{rig.at(R::DcsurfFlipControl, 1), rig.mmio.peek(rig.at(R::DcsurfFlipControl, 1))},
                                 {rig.at(R::DcsurfPrimaryMetaSurfaceAddressHighC, 1), 0x13},
                                 {rig.at(R::DcsurfPrimaryMetaSurfaceAddressC, 1), 0x1000},
                                 {rig.at(R::DcsurfPrimaryMetaSurfaceAddressHigh, 1), 0x13},
                                 {rig.at(R::DcsurfPrimaryMetaSurfaceAddress, 1), 0},
                                 {rig.at(R::DcsurfPrimarySurfaceAddressHighC, 1), 0x12},
                                 {rig.at(R::DcsurfPrimarySurfaceAddressC, 1), 0x100},
                                 {rig.at(R::DcsurfPrimarySurfaceAddressHigh, 1), 0x12},
                                 {rig.at(R::DcsurfPrimarySurfaceAddress, 1), 0x34567800}}));
  CHECK(rig.mmio.writes().back().offset == rig.at(R::DcsurfPrimarySurfaceAddress, 1));
  // Stereo: the right eye goes into SECONDARY before the primary.
  rig.mmio.clear_log();
  AmdDisplayPlaneAddress right;
  right.luma = 0x9000;
  AmdDisplayPlaneAddress left;
  left.luma = 0x8000;
  CHECK(rig.hubp.flip(0, left, false, &right) == S::Ok);
  CHECK(rig.reg(R::DcsurfSecondarySurfaceAddress) == 0x9000 && rig.get(Fd::DcsurfFlipControl_SurfaceFlipType) == 0);
  CHECK(rig.mmio.writes().back().offset == rig.at(R::DcsurfPrimarySurfaceAddress));
  // Unaligned or too-wide addresses, or no luma: nothing is written.
  rig.mmio.clear_log();
  AmdDisplayPlaneAddress bad;
  bad.luma = 0x8010;
  CHECK(rig.hubp.flip(0, bad, false) == S::BadArgument);
  bad.luma = 0x8000;
  bad.meta = 0x40;
  CHECK(rig.hubp.flip(0, bad, false) == S::BadArgument);
  bad = AmdDisplayPlaneAddress{};
  CHECK(rig.hubp.flip(0, bad, false) == S::BadArgument);
  bad.luma = 1ull << 60;
  CHECK(rig.hubp.flip(0, bad, false) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());
  // Pending, earliest in use, flip interrupt.
  bool pending = false;
  rig.set(Fd::DcsurfFlipControl_SurfaceFlipPending, 1, 1);
  CHECK(rig.hubp.flip_pending(1, &pending) == S::Ok && pending);
  rig.set(Fd::DcsurfSurfaceEarliestInuse_SurfaceEarliestInuseAddress, 0x4000, 1);
  rig.set(Fd::DcsurfSurfaceEarliestInuseHigh_SurfaceEarliestInuseAddressHigh, 0x7, 1);
  uint64_t inuse = 0;
  CHECK(rig.hubp.earliest_in_use(1, &inuse) == S::Ok && inuse == 0x7'0000'4000ull);
  CHECK(rig.hubp.set_flip_interrupt(1, true) == S::Ok && rig.get(Fd::DcsurfSurfaceFlipInterrupt_SurfaceFlipIntMask, 1) == 1);
  CHECK(rig.hubp.acknowledge_flip(1) == S::Ok && rig.get(Fd::DcsurfSurfaceFlipInterrupt_SurfaceFlipClear, 1) == 1);
}

void test_blank() {
  {
    // DCN 1.0: BLANK_EN and TTU_DISABLE, then (non-zero register) NO_OUTSTANDING_REQ, 1 us x 200.
    Rig rig(ip(1, 0, 0));
    CHECK(rig.hubp.blank(0) == S::Timeout);
    CHECK(rig.time.total_delay_us() >= 200 && rig.time.total_delay_us() <= 210);
    CHECK(rig.get(Fd::DchubpCntl_HubpBlankEn) == 1 && rig.get(Fd::DchubpCntl_HubpTtuDisable) == 1);
    rig.set(Fd::DchubpCntl_HubpNoOutstandingReq, 1);
    CHECK(rig.hubp.blank(0) == S::Ok);
    CHECK(rig.hubp.unblank(0) == S::Ok && rig.get(Fd::DchubpCntl_HubpBlankEn) == 0 && rig.get(Fd::DchubpCntl_HubpTtuDisable) == 0);
  }
  {
    // DCN 2+: a gated HUBP (register 0) is blanked without waiting; otherwise wait first (1 us x 100000), then BLANK_EN with TTU on.
    Rig rig(ip(2, 0, 0));
    CHECK(rig.hubp.blank(2) == S::Ok && rig.time.total_delay_us() == 0);
    CHECK(rig.get(Fd::DchubpCntl_HubpBlankEn, 2) == 1 && rig.get(Fd::DchubpCntl_HubpTtuDisable, 2) == 0);
    rig.set(Fd::DchubpCntl_HubpBlankEn, 0, 1);
    rig.set(Fd::DchubpCntl_HubpVtgSel, 1, 1);
    CHECK(rig.hubp.blank(1) == S::Timeout && rig.get(Fd::DchubpCntl_HubpBlankEn, 1) == 0);
    CHECK(rig.time.total_delay_us() >= 100'000 && rig.time.total_delay_us() <= 100'100);
    rig.time.at(30, [&] { rig.set(Fd::DchubpCntl_HubpNoOutstandingReq, 1, 1); });
    CHECK(rig.hubp.blank(1) == S::Ok && rig.get(Fd::DchubpCntl_HubpBlankEn, 1) == 1);
    bool in_blank = true;
    CHECK(rig.hubp.blanked(1, &in_blank) == S::Ok && !in_blank);
    bool underflow = false;
    rig.set(Fd::DchubpCntl_HubpUnderflowStatus, 1, 1);
    CHECK(rig.hubp.underflow(1, &underflow) == S::Ok && underflow);
    CHECK(rig.hubp.clear_underflow(1) == S::Ok && rig.get(Fd::DchubpCntl_HubpUnderflowClear, 1) == 1);
  }
}

void test_cursor() {
  AmdDisplayCursor c;
  c.width = 32;
  CHECK(amd_display_cursor_lines_per_chunk(c) == 4);
  c.width = 64;
  CHECK(amd_display_cursor_lines_per_chunk(c) == 3);
  c.width = 128;
  CHECK(amd_display_cursor_lines_per_chunk(c) == 2);
  c.width = 129;
  CHECK(amd_display_cursor_lines_per_chunk(c) == 1);
  c.mode = AmdDisplayCursorMode::Monochrome;
  CHECK(amd_display_cursor_lines_per_chunk(c) == 4);
  // MALL: 64 x 64 ARGB is exactly 16 KiB (not cached), 128 pitch x 64 is cached; monochrome 256 x 256 = 32 KiB; FP64 64 x 64 = 32 KiB.
  AmdDisplayCursor m;
  m.pitch = 64;
  m.height = 64;
  CHECK(!amd_display_cursor_uses_mall(m));
  m.pitch = 128;
  CHECK(amd_display_cursor_uses_mall(m));
  m.mode = AmdDisplayCursorMode::Monochrome;
  m.pitch = 256;
  m.height = 256;
  CHECK(amd_display_cursor_uses_mall(m));
  m.height = 128;
  CHECK(!amd_display_cursor_uses_mall(m));
  m.mode = AmdDisplayCursorMode::Fp64Premultiplied;
  m.pitch = 64;
  m.height = 64;
  CHECK(amd_display_cursor_uses_mall(m));

  Rig rig(ip(2, 0, 0));
  // The companions list pipe 0's cursor only; pipe k sits at the HUBP stride.
  CHECK(rig.at(R::CursorControl, 2) - rig.at(R::CursorControl, 0) == rig.at(R::DchubpCntl, 2) - rig.at(R::DchubpCntl, 0));
  CHECK(rig.at(R::CursorControl, 5) != ~uint64_t{0} && rig.at(R::CursorControl, 6) == ~uint64_t{0});
  AmdDisplayCursor cur;
  cur.width = 64;
  cur.height = 48;
  cur.pitch = 128;
  cur.address = 0x3'0000'0100ull;
  cur.magnify = true;
  cur.colour0 = 0x123456;
  CHECK(rig.hubp.set_cursor(2, 2, cur) == S::Ok);
  CHECK(rig.get(Fd::CursorControl_CursorMode, 2) == 2 && rig.get(Fd::CursorControl_CursorPitch, 2) == 1);
  CHECK(rig.get(Fd::CursorControl_CursorLinesPerChunk, 2) == 3 && rig.get(Fd::CursorControl_Cursor2xMagnify, 2) == 1);
  CHECK(rig.get(Fd::CursorControl_CursorEnable, 2) == 0);
  CHECK(rig.get(Fd::CursorSize_CursorWidth, 2) == 64 && rig.get(Fd::CursorSize_CursorHeight, 2) == 48);
  CHECK(rig.reg(R::CursorSurfaceAddress, 2) == 0x100 && rig.reg(R::CursorSurfaceAddressHigh, 2) == 3);
  CHECK(rig.get(Fd::CursorSettings_Cursor0ChunkHdlAdjust, 2) == 3 && rig.get(Fd::CursorSettings_Cursor0DstYOffset, 2) == 0);
  CHECK(rig.get(Fd::DppCursor0Control_Cur0Mode, 2) == 2 && rig.get(Fd::DppCursor0Color0_Cur0Color0, 2) == 0x123456);
  // Nothing else of pipe 0 was touched.
  CHECK(rig.reg(R::CursorControl, 0) == 0);
  CHECK(rig.hubp.set_cursor_position(2, 2, 100, 200, 3, 4, 7, true) == S::Ok);
  CHECK(rig.get(Fd::CursorPosition_CursorXPosition, 2) == 100 && rig.get(Fd::CursorPosition_CursorYPosition, 2) == 200);
  CHECK(rig.get(Fd::CursorHotSpot_CursorHotSpotX, 2) == 3 && rig.get(Fd::CursorHotSpot_CursorHotSpotY, 2) == 4);
  CHECK(rig.get(Fd::CursorDstOffset_CursorDstXOffset, 2) == 7);
  CHECK(rig.get(Fd::CursorControl_CursorEnable, 2) == 1 && rig.get(Fd::DppCursor0Control_Cur0Enable, 2) == 1);
  CHECK(rig.hubp.set_cursor_position(2, 2, 1u << 20, 0, 0, 0, 0, true) == S::BadArgument);
  // Failures.
  AmdDisplayCursor bad = cur;
  bad.pitch = 100;
  CHECK(rig.hubp.set_cursor(2, 2, bad) == S::BadArgument);
  bad = cur;
  bad.width = 129;
  CHECK(rig.hubp.set_cursor(2, 2, bad) == S::BadArgument);
  bad = cur;
  bad.height = 0;
  CHECK(rig.hubp.set_cursor(2, 2, bad) == S::BadArgument);
  bad = cur;
  bad.address = 0x3'0000'0180ull;
  CHECK(rig.hubp.set_cursor(2, 2, bad) == S::BadArgument);
  CHECK(rig.hubp.set_cursor(9, 2, cur) == S::MissingRegister);

  // DCN 1.0 lists every pipe (CURSOR_SETTINS spelling); its 2-bit mode has no FP64 modes and there is no 2x magnify.
  Rig r1(ip(1, 0, 0));
  CHECK(r1.at(R::CursorSettings, 3) != ~uint64_t{0});
  cur.magnify = false;
  CHECK(r1.hubp.set_cursor(3, 3, cur) == S::Ok && r1.get(Fd::CursorSettings_Cursor0ChunkHdlAdjust, 3) == 3);
  cur.mode = AmdDisplayCursorMode::Fp64Premultiplied;
  CHECK(r1.hubp.set_cursor(3, 3, cur) == S::BadArgument);
  cur.mode = AmdDisplayCursorMode::PremultipliedAlpha;
  cur.magnify = true;
  CHECK(r1.hubp.set_cursor(3, 3, cur) == S::NotSupported);

  // DCN 6.0 spells the four pipes out (CURSOR0_<k>_).
  Rig r60(ip(6, 0, 0));
  CHECK(r60.at(R::CursorControl, 3) - r60.at(R::CursorControl, 0) == r60.at(R::DchubpCntl, 3) - r60.at(R::DchubpCntl, 0));
}

void test_mall() {
  Rig r2(ip(2, 0, 0));
  CHECK(r2.hubp.set_mall(0, AmdDisplayMallUse::StaticScreen, false) == S::NotSupported);
  Rig rig(ip(3, 2, 0));
  CHECK(rig.hubp.set_mall(1, AmdDisplayMallUse::StaticScreen, true) == S::Ok);
  CHECK(rig.get(Fd::DchubpMallConfig_UseMallSel, 1) == 2 && rig.get(Fd::DchubpMallConfig_UseMallForCursor, 1) == 1);
  CHECK(rig.get(Fd::DchubpVmpgConfig_ForceOneRowForFrame, 1) == 0 && rig.get(Fd::CursorControl_CursorReqMode, 1) == 0);
  // SubVP phantom: sub-viewport, never the cursor, one row per frame, cursor fetched at prefetch.
  CHECK(rig.hubp.set_mall(1, AmdDisplayMallUse::SubViewport, true) == S::Ok);
  CHECK(rig.get(Fd::DchubpMallConfig_UseMallSel, 1) == 1 && rig.get(Fd::DchubpMallConfig_UseMallForCursor, 1) == 0);
  CHECK(rig.get(Fd::DchubpVmpgConfig_ForceOneRowForFrame, 1) == 1 && rig.get(Fd::CursorControl_CursorReqMode, 1) == 1);
  CHECK(rig.hubp.set_mall(1, AmdDisplayMallUse(3), false) == S::BadArgument);
}

}  // namespace

int main() {
  test_formats();
  test_program_dcn2();
  test_program_dcn3_and_dcn4();
  test_vm_dcn1();
  test_flip();
  test_blank();
  test_cursor();
  test_mall();
  if (g_failed != 0) {
    printf("AmdDisplayHubpTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdDisplayHubpTest: all passed\n");
  return 0;
}
