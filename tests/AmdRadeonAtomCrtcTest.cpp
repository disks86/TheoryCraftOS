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

// The ATOM CRTC tables (RadeonKmsCore/AmdRadeonAtomCrtc) against docs/Hardware/AMD/RadeonKmsCore.md 12.5, 12.6 and 12.9 and
// AtomBios.md 12.9: the argument bytes of every table, the mode-misc bits, the DTD form with borders, the overscan of centring and
// aspect scaling, the DCE8 VGA-control bit around BlankCRTC (register model and table run in one order), the scaler on r4xx, the
// three SelectCRTC_Source forms, the DPMS, prepare and commit orders per DCE generation, the timing table chosen per generation, a
// failing step that does not stop the rest, and the refusals (no such CRTC, borders larger than the mode, unknown revisions).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAmdRadeonAtom.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCrtc.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;
namespace ps = hardware::amd_radeon::atom::ps;
namespace cmd = hardware::amd_radeon::atom::cmd;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using F = FakeAmdRadeonAtom;

struct Card {
  EventLog log;
  FakeDriverTime time;
  RegisterModel mmio;
  AmdRadeonChip chip;
  AmdRadeonRegisterAccess access;
  FakeAmdRadeonAtom atom;
  AmdRadeonAtomCrtc crtc;
  Card(Family family, uint32_t flags = flag::kPcie)
      : mmio("mmio", 0x40000, &log), chip(family, flags, 0x1234), access(mmio, chip, time), crtc(atom, access, chip) {
    atom.log = &log;
    for (uint32_t t : {cmd::kEnableCRTC, cmd::kEnableCRTCMemReq, cmd::kBlankCRTC, cmd::kEnableDispPowerGating,
                       cmd::kUpdateCRTCDoubleBufferRegisters, cmd::kSetCRTCUsingDTDTiming, cmd::kSetCRTCTiming, cmd::kSetCRTCOverScan,
                       cmd::kEnableScaler, cmd::kEnableYUV})
      atom.table(t, 1, 1);
    atom.table(cmd::kSelectCRTCSource, 1, 3);
  }
  std::vector<uint32_t> order() const {
    std::vector<uint32_t> v;
    for (const F::Run& r : atom.runs) v.push_back(r.index);
    return v;
  }
};

// 1920x1080 at 148.5 MHz (CEA 16): sync 2008-2052, total 2200; lines 1084-1089, total 1125.
AtomCrtcTiming hd() {
  AtomCrtcTiming t;
  t.hdisplay = 1920, t.hsync_start = 2008, t.hsync_end = 2052, t.htotal = 2200, t.hblank_end = 2200;
  t.vdisplay = 1080, t.vsync_start = 1084, t.vsync_end = 1089, t.vtotal = 1125, t.vblank_end = 1125;
  return t;
}

void mode_misc() {
  AtomCrtcTiming t = hd();
  CHECK(atom_mode_misc(t) == 0);
  t.nhsync = t.nvsync = true;
  CHECK(atom_mode_misc(t) == (atom::def::kAtomHsyncPolarity | atom::def::kAtomVsyncPolarity));
  t = hd();
  t.interlace = true, t.csync = true, t.double_clock = true;
  CHECK(atom_mode_misc(t) == (atom::def::kAtomInterlace | atom::def::kAtomCompositesync | atom::def::kAtomDoubleClockMode));
  t = hd();
  t.double_scan = true;
  CHECK(atom_mode_misc(t) == (atom::def::kAtomHReplicationby2 | atom::def::kAtomVReplicationby2));
  // The ATOM bit values (atombios.h): H polarity 0x02, V polarity 0x04, interlace 0x80.
  CHECK(atom::def::kAtomHsyncPolarity == 0x2 && atom::def::kAtomVsyncPolarity == 0x4 && atom::def::kAtomInterlace == 0x80);
}

void overscan_values() {
  AtomOverscan o;
  // Centring 1280x720 on 1920x1080: 320 each side, 180 top and bottom.
  CHECK(atom_overscan(RmxType::Centre, 1280, 720, 1920, 1080, 0, 0, &o) && o.left == 320 && o.right == 320 && o.top == 180 && o.bottom == 180);
  // Aspect: 1024x768 (4:3) on 1920x1080: a1 = 768 * 1920 > a2 = 1080 * 1024, bars left and right of (1920 - 1080*1024/768) / 2 = 240.
  CHECK(atom_overscan(RmxType::Aspect, 1024, 768, 1920, 1080, 0, 0, &o) && o.left == 240 && o.right == 240 && o.top == 0);
  // Aspect: 1920x800 on 1920x1200: bars top and bottom of (1200 - 800) / 2 = 200.
  CHECK(atom_overscan(RmxType::Aspect, 1920, 800, 1920, 1200, 0, 0, &o) && o.top == 200 && o.bottom == 200 && o.left == 0);
  // Same aspect: nothing.
  CHECK(atom_overscan(RmxType::Aspect, 1280, 720, 1920, 1080, 0, 0, &o) && o.left == 0 && o.top == 0);
  // Full and off: the underscan borders.
  CHECK(atom_overscan(RmxType::Full, 1920, 1080, 1920, 1080, 76, 49, &o) && o.left == 76 && o.right == 76 && o.top == 49 && o.bottom == 49);
  CHECK(atom_overscan(RmxType::Off, 1920, 1080, 1920, 1080, 0, 0, &o) && o.left == 0);
  // A mode larger than the panel cannot be centred or kept in aspect; a zero mode is refused.
  CHECK(!atom_overscan(RmxType::Centre, 2560, 1440, 1920, 1080, 0, 0, &o));
  CHECK(!atom_overscan(RmxType::Aspect, 2560, 1080, 1920, 1080, 0, 0, &o));
  CHECK(!atom_overscan(RmxType::Aspect, 0, 0, 1920, 1080, 0, 0, &o));
}

void single_tables() {
  Card c(Family::Juniper);
  CHECK(c.crtc.crtc_count() == 6);
  CHECK(c.crtc.enable_crtc(3, true) == AtomCall::Ok);
  const F::Run r = c.atom.runs.back();
  CHECK(r.index == cmd::kEnableCRTC && r.args.size() == 4 && F::u8(r, 0) == 3 && F::u8(r, 1) == 1);
  CHECK(c.crtc.lock(2, false) == AtomCall::Ok && c.atom.runs.back().index == cmd::kUpdateCRTCDoubleBufferRegisters && F::u8(c.atom.runs.back(), 1) == 0);
  CHECK(c.crtc.enable_yuv(1, true) == AtomCall::Ok && F::u8(c.atom.runs.back(), ps::EnableYuvParameters::kUcEnable) == 1 &&
        F::u8(c.atom.runs.back(), ps::EnableYuvParameters::kUcCRTC) == 1);
  CHECK(c.crtc.blank(0, true) == AtomCall::Ok && c.atom.runs.back().args.size() == 8 && F::u8(c.atom.runs.back(), 1) == 1);
  // Not on DCE4: power gating; memory requests exist from DCE3 to DCE5.
  CHECK(c.crtc.power_gate(0, true) == AtomCall::NotApplicable);
  CHECK(c.crtc.enable_mem_req(0, true) == AtomCall::Ok && c.atom.runs.back().index == cmd::kEnableCRTCMemReq);
  // No such CRTC: nothing runs.
  const size_t runs = c.atom.runs.size();
  CHECK(c.crtc.enable_crtc(6, true) == AtomCall::BadArgument && c.crtc.blank(9, true) == AtomCall::BadArgument);
  CHECK(c.crtc.set_overscan(6, AtomOverscan()) == AtomCall::BadArgument && c.atom.runs.size() == runs);
  // A missing table.
  c.atom.tables.erase(cmd::kEnableYUV);
  CHECK(c.crtc.enable_yuv(0, false) == AtomCall::NoTable);

  Card tahiti(Family::Tahiti);
  CHECK(tahiti.crtc.power_gate(4, true) == AtomCall::Ok);
  const F::Run g = tahiti.atom.runs.back();
  CHECK(g.index == cmd::kEnableDispPowerGating && F::u8(g, 0) == 4 && F::u8(g, 1) == 1);
  CHECK(tahiti.crtc.enable_mem_req(0, true) == AtomCall::NotApplicable);
  Card rv610(Family::RV610);
  CHECK(rv610.crtc.enable_mem_req(0, true) == AtomCall::NotApplicable && rv610.crtc.crtc_count() == 2);
}

void dtd_timing() {
  Card c(Family::Juniper);
  AtomCrtcTiming t = hd();
  t.nhsync = true;
  CHECK(c.crtc.set_dtd_timing(1, t, 0, 0) == AtomCall::Ok);
  F::Run r = c.atom.runs.back();
  CHECK(r.index == cmd::kSetCRTCUsingDTDTiming && r.args.size() == 24);
  CHECK(F::u16(r, 0) == 1920 && F::u16(r, 2) == 280 && F::u16(r, 4) == 1080 && F::u16(r, 6) == 45);
  CHECK(F::u16(r, 8) == 88 && F::u16(r, 10) == 44 && F::u16(r, 12) == 4 && F::u16(r, 14) == 5);
  CHECK(F::u16(r, 16) == atom::def::kAtomHsyncPolarity && F::u8(r, 18) == 0 && F::u8(r, 19) == 0 && F::u8(r, 20) == 1);
  // Underscan borders 76/49: the active area shrinks by both borders and the blanking grows by them; the sync offset by one.
  CHECK(c.crtc.set_dtd_timing(0, hd(), 76, 49) == AtomCall::Ok);
  r = c.atom.runs.back();
  CHECK(F::u16(r, 0) == 1920 - 152 && F::u16(r, 2) == 280 + 152 && F::u16(r, 4) == 1080 - 98 && F::u16(r, 6) == 45 + 98);
  CHECK(F::u16(r, 8) == 88 + 76 && F::u16(r, 12) == 4 + 49 && F::u8(r, 18) == 76 && F::u8(r, 19) == 49);
  // Borders wider than the mode; a sync before the active end; a sync end before its start.
  const size_t runs = c.atom.runs.size();
  CHECK(c.crtc.set_dtd_timing(0, hd(), 961, 0) == AtomCall::BadArgument);
  t = hd();
  t.hsync_start = 1900;
  CHECK(c.crtc.set_dtd_timing(0, t, 0, 0) == AtomCall::BadArgument);
  t = hd();
  t.vsync_end = 1000;
  CHECK(c.crtc.set_dtd_timing(0, t, 0, 0) == AtomCall::BadArgument);
  t = hd();
  t.hblank_end = 100;
  CHECK(c.crtc.set_dtd_timing(0, t, 0, 0) == AtomCall::BadArgument && c.atom.runs.size() == runs);
  // A value too wide for its 16-bit field: the block is refused, nothing runs.
  t = hd();
  t.hsync_end = t.hsync_start + 0x10000;
  CHECK(c.crtc.set_dtd_timing(0, t, 0, 0) == AtomCall::BadArgument && c.atom.runs.size() == runs);
}

void crtc_timing() {
  Card c(Family::RV515);
  CHECK(c.crtc.set_timing(1, hd(), 8, 4) == AtomCall::Ok);
  const F::Run r = c.atom.runs.back();
  CHECK(r.index == cmd::kSetCRTCTiming && F::u16(r, 0) == 2200 && F::u16(r, 2) == 1920 && F::u16(r, 4) == 2008 && F::u16(r, 6) == 44);
  CHECK(F::u16(r, 8) == 1125 && F::u16(r, 10) == 1080 && F::u16(r, 12) == 1084 && F::u16(r, 14) == 5 && F::u8(r, 0x12) == 1);
  CHECK(F::u8(r, 0x13) == 8 && F::u8(r, 0x14) == 8 && F::u8(r, 0x15) == 4 && F::u8(r, 0x16) == 4);
  AtomCrtcTiming t = hd();
  t.hsync_end = 2000;
  CHECK(c.crtc.set_timing(0, t, 0, 0) == AtomCall::BadArgument);
  AtomOverscan o;
  o.left = 1, o.right = 2, o.top = 3, o.bottom = 4;
  CHECK(c.crtc.set_overscan(1, o) == AtomCall::Ok);
  const F::Run s = c.atom.runs.back();
  CHECK(F::u16(s, 0) == 2 && F::u16(s, 2) == 1 && F::u16(s, 4) == 4 && F::u16(s, 6) == 3 && F::u8(s, 8) == 1 && s.args.size() == 12);
}

void scaler() {
  Card avivo(Family::RV515);
  CHECK(avivo.crtc.enable_scaler(1, ScalerMode::Expansion, 7) == AtomCall::Ok);
  F::Run r = avivo.atom.runs.back();
  CHECK(F::u8(r, 0) == 1 && F::u8(r, 1) == 2 && F::u8(r, 2) == 0);   // the TV standard only with multi-tap
  CHECK(avivo.crtc.enable_scaler(0, ScalerMode::MultiTap, 7) == AtomCall::Ok && F::u8(avivo.atom.runs.back(), 1) == 3 &&
        F::u8(avivo.atom.runs.back(), 2) == 7);
  CHECK(avivo.crtc.enable_scaler(0, ScalerMode::Disable, 0) == AtomCall::Ok && F::u8(avivo.atom.runs.back(), 1) == 0);
  // r4xx: one scaler on CRTC 0, and "disabled" is sent as centred.
  Card r420(Family::R420);
  CHECK(r420.crtc.enable_scaler(0, ScalerMode::Disable, 0) == AtomCall::Ok && F::u8(r420.atom.runs.back(), 1) == 1);
  CHECK(r420.crtc.enable_scaler(1, ScalerMode::Expansion, 0) == AtomCall::NotApplicable && r420.atom.runs.size() == 1);
  // set_scaling: overscan then scaler; the r4xx second CRTC has no scaler and that is no failure.
  r420.atom.runs.clear();
  CHECK(r420.crtc.set_scaling(1, AtomOverscan(), ScalerMode::Expansion, 0) == AtomCall::Ok);
  CHECK(r420.order() == std::vector<uint32_t>{cmd::kSetCRTCOverScan});
  avivo.atom.runs.clear();
  CHECK(avivo.crtc.set_scaling(1, AtomOverscan(), ScalerMode::Centre, 0) == AtomCall::Ok);
  CHECK(avivo.order() == (std::vector<uint32_t>{cmd::kSetCRTCOverScan, cmd::kEnableScaler}));
  avivo.atom.fail_run = static_cast<int>(avivo.atom.runs.size());
  CHECK(avivo.crtc.set_scaling(0, AtomOverscan(), ScalerMode::Centre, 0) == AtomCall::Failed && avivo.atom.runs.back().index == cmd::kSetCRTCOverScan);
}

void crtc_source() {
  Card c(Family::Juniper);
  AtomCrtcSource s;
  s.device_index = 5, s.encoder_id = 0x20, s.encoder_mode = 3, s.dst_bpc = 2;
  CHECK(c.crtc.select_source(2, s) == AtomCall::Ok);
  F::Run r = c.atom.runs.back();
  CHECK(F::u8(r, 0) == 2 && F::u8(r, 1) == 0x20 && F::u8(r, 2) == 3 && F::u8(r, 3) == 2);
  c.atom.table(cmd::kSelectCRTCSource, 1, 2);
  CHECK(c.crtc.select_source(1, s) == AtomCall::Ok);
  r = c.atom.runs.back();
  CHECK(F::u8(r, 0) == 1 && F::u8(r, 1) == 0x20 && F::u8(r, 2) == 3 && F::u8(r, 3) == 0);
  c.atom.table(cmd::kSelectCRTCSource, 1, 1);
  CHECK(c.crtc.select_source(1, s) == AtomCall::Ok);
  r = c.atom.runs.back();
  CHECK(F::u8(r, 0) == 1 && F::u8(r, 1) == 5 && F::u8(r, 2) == 0);
  const size_t runs = c.atom.runs.size();
  c.atom.table(cmd::kSelectCRTCSource, 1, 4);
  CHECK(c.crtc.select_source(1, s) == AtomCall::UnknownRevision);
  c.atom.table(cmd::kSelectCRTCSource, 2, 1);
  CHECK(c.crtc.select_source(1, s) == AtomCall::UnknownRevision && c.atom.runs.size() == runs);
  c.atom.tables.erase(cmd::kSelectCRTCSource);
  CHECK(c.crtc.select_source(1, s) == AtomCall::NoTable);
}

void dce8_blank() {
  Card c(Family::Bonaire);
  c.mmio.define(0x3e0).reset_value(0x300);
  CHECK(c.crtc.blank(2, true) == AtomCall::Ok);
  // The VGA bit is set, the table runs, the old value is written back.
  CHECK(c.log.in_order({"mmio r 0x3e0 0x300", "mmio w 0x3e0 0x301", "atom " + std::to_string(cmd::kBlankCRTC) + " 0201000000000000",
                        "mmio w 0x3e0 0x300"}));
  CHECK(c.mmio.peek(0x3e0) == 0x300);
  // Put back after a failing table too.
  c.atom.fail_run = static_cast<int>(c.atom.runs.size());
  CHECK(c.crtc.blank(2, false) == AtomCall::Failed && c.mmio.peek(0x3e0) == 0x300);
  // Other CRTCs use their own register; DCE6 touches none.
  CHECK(c.crtc.blank(5, false) == AtomCall::Ok && c.log.contains("mmio w 0x3ec 0x1"));
  Card tahiti(Family::Tahiti);
  CHECK(tahiti.crtc.blank(0, true) == AtomCall::Ok && tahiti.mmio.accesses().empty());
}

void sequences() {
  // DCE4: on = EnableCRTC, MemReq, Blank off; off = Blank on, MemReq off, EnableCRTC off.
  Card c(Family::Juniper);
  CHECK(c.crtc.dpms(1, true, false) == AtomCall::Ok);
  CHECK(c.order() == (std::vector<uint32_t>{cmd::kEnableCRTC, cmd::kEnableCRTCMemReq, cmd::kBlankCRTC}));
  CHECK(F::u8(c.atom.runs[2], 1) == 0 && F::u8(c.atom.runs[0], 1) == 1);
  c.atom.runs.clear();
  CHECK(c.crtc.dpms(1, false, true) == AtomCall::Ok);
  CHECK(c.order() == (std::vector<uint32_t>{cmd::kBlankCRTC, cmd::kEnableCRTCMemReq, cmd::kEnableCRTC}));
  CHECK(F::u8(c.atom.runs[0], 1) == 1 && F::u8(c.atom.runs[1], 1) == 0 && F::u8(c.atom.runs[2], 1) == 0);
  // Off for a CRTC that was not on: no blank.
  c.atom.runs.clear();
  CHECK(c.crtc.dpms(1, false, false) == AtomCall::Ok);
  CHECK(c.order() == (std::vector<uint32_t>{cmd::kEnableCRTCMemReq, cmd::kEnableCRTC}));
  // A failing first step: the others still run, the failure is returned.
  c.atom.runs.clear();
  c.atom.fail_run = 0;
  CHECK(c.crtc.dpms(0, true, false) == AtomCall::Failed && c.atom.runs.size() == 3);
  c.atom.fail_run = -1;
  // prepare: lock, then off; commit: on, then unlock.
  c.atom.runs.clear();
  CHECK(c.crtc.prepare(0, true) == AtomCall::Ok);
  CHECK(c.order() == (std::vector<uint32_t>{cmd::kUpdateCRTCDoubleBufferRegisters, cmd::kBlankCRTC, cmd::kEnableCRTCMemReq, cmd::kEnableCRTC}));
  CHECK(F::u8(c.atom.runs[0], 1) == 1);
  c.atom.runs.clear();
  CHECK(c.crtc.commit(0) == AtomCall::Ok);
  CHECK(c.order() == (std::vector<uint32_t>{cmd::kEnableCRTC, cmd::kEnableCRTCMemReq, cmd::kBlankCRTC, cmd::kUpdateCRTCDoubleBufferRegisters}));
  CHECK(F::u8(c.atom.runs[3], 1) == 0);
  // DCE6: power gating off first, no memory requests.
  Card t(Family::Pitcairn);
  CHECK(t.crtc.prepare(3, true) == AtomCall::Ok);
  CHECK(t.order() == (std::vector<uint32_t>{cmd::kEnableDispPowerGating, cmd::kUpdateCRTCDoubleBufferRegisters, cmd::kBlankCRTC, cmd::kEnableCRTC}));
  CHECK(F::u8(t.atom.runs[0], 0) == 3 && F::u8(t.atom.runs[0], 1) == 0);
  CHECK(t.crtc.prepare(6, true) == AtomCall::BadArgument && t.crtc.commit(7) == AtomCall::BadArgument && t.crtc.dpms(8, true, true) == AtomCall::BadArgument);
}

void mode_timing() {
  Card dce4(Family::Cypress);
  CHECK(dce4.crtc.set_mode_timing(0, hd(), 0, 0, true) == AtomCall::Ok && dce4.order() == std::vector<uint32_t>{cmd::kSetCRTCUsingDTDTiming});
  Card avivo(Family::RV770);
  CHECK(avivo.crtc.set_mode_timing(1, hd(), 0, 0, false) == AtomCall::Ok && avivo.order() == std::vector<uint32_t>{cmd::kSetCRTCUsingDTDTiming});
  avivo.atom.runs.clear();
  CHECK(avivo.crtc.set_mode_timing(1, hd(), 0, 0, true) == AtomCall::Ok && avivo.order() == std::vector<uint32_t>{cmd::kSetCRTCTiming});
  Card r4xx(Family::R420);
  CHECK(r4xx.crtc.set_mode_timing(0, hd(), 0, 0, false) == AtomCall::Ok);
  CHECK(r4xx.order() == (std::vector<uint32_t>{cmd::kSetCRTCTiming, cmd::kSetCRTCUsingDTDTiming}));
  r4xx.atom.runs.clear();
  CHECK(r4xx.crtc.set_mode_timing(1, hd(), 0, 0, false) == AtomCall::Ok && r4xx.order() == std::vector<uint32_t>{cmd::kSetCRTCTiming});
  r4xx.atom.runs.clear();
  r4xx.atom.fail_run = static_cast<int>(r4xx.atom.runs.size());
  CHECK(r4xx.crtc.set_mode_timing(0, hd(), 0, 0, false) == AtomCall::Failed && r4xx.order() == std::vector<uint32_t>{cmd::kSetCRTCTiming});
}

// Bit flips in the timing fed to the DTD table: every result is either a refusal or a block whose fields are the arithmetic of the
// flipped timing, never an out-of-structure write.
void flipped_timings() {
  Card c(Family::Juniper);
  uint32_t ok = 0, refused = 0;
  for (uint32_t field = 0; field < 10; ++field) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      AtomCrtcTiming t = hd();
      uint32_t* f[10] = {&t.hdisplay, &t.hsync_start, &t.hsync_end, &t.htotal, &t.hblank_end,
                         &t.vdisplay, &t.vsync_start, &t.vsync_end, &t.vtotal, &t.vblank_end};
      *f[field] ^= 1u << bit;
      const AtomCall r = c.crtc.set_dtd_timing(0, t, 4, 4);
      if (r == AtomCall::Ok) {
        ++ok;
        const F::Run& run = c.atom.runs.back();
        if (run.args.size() != 24 || F::u16(run, 0) != t.hdisplay - 8 || F::u16(run, 10) != t.hsync_end - t.hsync_start) ++g_failed;
      } else {
        ++refused;
        if (r != AtomCall::BadArgument) ++g_failed;
      }
    }
  }
  CHECK(ok > 0 && refused > 0 && ok + refused == 320);
}

}  // namespace

int main() {
  mode_misc();
  overscan_values();
  single_tables();
  dtd_timing();
  crtc_timing();
  scaler();
  crtc_source();
  dce8_blank();
  sequences();
  mode_timing();
  flipped_timings();
  if (g_failed) {
    printf("AmdRadeonAtomCrtcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonAtomCrtcTest: all passed\n");
  return 0;
}
