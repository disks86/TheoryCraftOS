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

// The AMD display writeback (DisplayCore.md 13.1, Sequences 3 and 4.7, Dml 7): the bandwidth arithmetic worked by hand, and the DWB,
// MCIF_WB, warm-up and DWB colour programming against register models of DCN 2.0, 2.1, 3.0, 3.1, 3.2 and 4.0.1, with the refusals of
// DCN 1.0, 2.0.1, 6.0 and DCE, and bad arguments that write nothing.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDwb.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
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

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity navi10() { return amd_display_identify_by_family(uint16_t(AmdGpuFamily::Nv), 1, 0x731F); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayIdentity id;
  AmdDisplayRegisterMap map;
  AmdDisplayDwb dwb;
  explicit Rig(AmdDisplayIdentity identity)
      : id(identity), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), dwb(map, time, id.version) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  bool has(Fd f) const { return map.has_field(f); }
  uint32_t take(Fd f, uint64_t raw) const { return map.field(f).take(uint32_t(raw)); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return take(f, mmio.peek(at(f, instance))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), map.field(f).place(v), map.field(f).mask()); }
  uint32_t reg(R r, uint32_t instance = 0) const { return uint32_t(mmio.peek(at(r, instance))); }
  uint64_t laid(R anchor, uint32_t dwords) const { return mmio.peek(at(anchor) + dwords * 4ull); }
  size_t writes(R r, uint32_t instance = 0) const { return mmio.writes_to(at(r, instance)).size(); }
  // The position of the first write to `r` in the log (SIZE_MAX when none).
  size_t first(R r, uint32_t instance = 0) const {
    const std::vector<RegisterModel::Write> log = mmio.writes();
    const uint64_t offset = at(r, instance);
    for (size_t i = 0; i < log.size(); ++i) {
      if (log[i].offset == offset) return i;
    }
    return SIZE_MAX;
  }
  size_t last(R r, uint32_t instance = 0) const {
    const std::vector<RegisterModel::Write> log = mmio.writes();
    const uint64_t offset = at(r, instance);
    size_t found = SIZE_MAX;
    for (size_t i = 0; i < log.size(); ++i) {
      if (log[i].offset == offset) found = i;
    }
    return found;
  }
};

AmdMcifWbBuffers buffers() {
  AmdMcifWbBuffers b;
  b.luma[0] = 0x12'3456'7800;
  b.luma[1] = 0x0105'0000'0100;
  b.luma[2] = 0x101;   // low byte 1: rounds down
  b.luma[3] = 0x102;   // anything else: up
  b.chroma[0] = 0x2000;
  b.luma_pitch = 1920 * 4;    // 0x1E00 = 30 units
  b.chroma_pitch = 0;
  b.dest_height = 1080;
  return b;
}

// ---------------------------------------------------------------------------------------------------------------- arithmetic

void test_arithmetic() {
  uint32_t tpp = 0;
  CHECK(amd_dwb_time_per_pixel(AmdDwbShape::Converter, 148500, &tpp) == S::Ok && tpp == 107);      // 16 x 10^6 / 148500
  CHECK(amd_dwb_time_per_pixel(AmdDwbShape::FrameCapture, 148500, &tpp) == S::Ok && tpp == 430);   // 64 x 10^6 / 148500
  CHECK(amd_dwb_time_per_pixel(AmdDwbShape::FrameCapture, 0, &tpp) == S::BadArgument);
  CHECK(amd_dwb_time_per_pixel(AmdDwbShape::None, 148500, &tpp) == S::BadArgument);

  uint32_t urgent = 0;
  // DCN 2 packed: 107 / 4 = 26 per byte, (0x200 + 0x140) x 26 x 32 / 16 = 43264, less 3000.
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::Converter, 107, AmdMcifWbPacking::Packed444, 3000, &urgent) == S::Ok && urgent == 40264);
  // Planar 4:2:0 8-bit: 0x140 x 107 x 2 = 68480; P010: 107 x 819 / 1024 = 85, 0x140 x 85 x 2 = 54400.
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::Converter, 107, AmdMcifWbPacking::Planar420, 0, &urgent) == S::Ok && urgent == 68480);
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::Converter, 107, AmdMcifWbPacking::Planar420P010, 0, &urgent) == S::Ok && urgent == 54400);
  // A tiny time per pixel still counts one per byte; a watermark above the capacity gives 0.
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::Converter, 2, AmdMcifWbPacking::Packed444, 0, &urgent) == S::Ok && urgent == 1664);
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::Converter, 107, AmdMcifWbPacking::Packed444, 50000, &urgent) == S::Ok && urgent == 0);
  // DCN 3: 430 / 4 = 107, 0xB40 x 107 x 32 >> 6 = 154080, less 4000; 64-bit 430 / 8 = 53, 76320.
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::FrameCapture, 430, AmdMcifWbPacking::Bits32, 4000, &urgent) == S::Ok && urgent == 150080);
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::FrameCapture, 430, AmdMcifWbPacking::Bits64, 0, &urgent) == S::Ok && urgent == 76320);
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::FrameCapture, 430, AmdMcifWbPacking::Packed444, 0, &urgent) == S::BadArgument);
  CHECK(amd_dwb_max_scaled_time_to_urgent(AmdDwbShape::Converter, 430, AmdMcifWbPacking::Bits32, 0, &urgent) == S::BadArgument);

  // Dml 7.1: two writebacks add the chunk time 2 KB x 1024 / 32 / 600 MHz = 106 ns; DML2 adds USR to all three.
  AmdDwbWatermarkInputs in;
  in.active_writebacks = 2;
  in.writeback_latency_ns = 7000;
  in.dram_change_latency_ns = 10000;
  in.fclk_change_latency_ns = 2000;
  in.chunk_kb = 2;
  in.socclk_khz = 600000;
  in.usr_retraining = true;
  in.usr_latency_ns = 500;
  AmdDwbWatermarks w{};
  CHECK(amd_dwb_watermarks(in, &w) == S::Ok && w.urgent_ns == 7606 && w.dram_change_ns == 17606 && w.fclk_change_ns == 9606);
  in.model = AmdDwbWatermarkModel::Dml1Dcn32;
  CHECK(amd_dwb_watermarks(in, &w) == S::Ok && w.urgent_ns == 7106 && w.dram_change_ns == 17606 && w.fclk_change_ns == 9606);
  in.model = AmdDwbWatermarkModel::Dml1;
  CHECK(amd_dwb_watermarks(in, &w) == S::Ok && w.urgent_ns == 7106 && w.dram_change_ns == 17106);
  in.active_writebacks = 1;   // no chunk term
  CHECK(amd_dwb_watermarks(in, &w) == S::Ok && w.urgent_ns == 7000 && w.dram_change_ns == 17000 && w.fclk_change_ns == 9000);
  in.active_writebacks = 0;
  CHECK(amd_dwb_watermarks(in, &w) == S::BadArgument);
  in.active_writebacks = 2;
  in.socclk_khz = 0;
  CHECK(amd_dwb_watermarks(in, &w) == S::BadArgument);
  in.socclk_khz = 600000;
  in.writeback_latency_ns = 0xFFFFFFFFu;
  CHECK(amd_dwb_watermarks(in, &w) == S::BadArgument);

  // Dml 7.2: 12 KB at 1920x1080 from 1080 lines of 2200 at 148.5 MHz: 518.4 bytes per us, 23.7037 us; 64-bit halves it.
  AmdDwbHidingInputs h;
  h.interface_buffer_kb = 12;
  h.dest_width = 1920;
  h.dest_height = 1080;
  h.source_height = 1080;
  h.h_total = 2200;
  h.pixel_clock_khz = 148500;
  uint64_t hiding = 0;
  CHECK(amd_dwb_hiding_time(h, &hiding) == S::Ok && hiding == 23703);
  h.bits64 = true;
  CHECK(amd_dwb_hiding_time(h, &hiding) == S::Ok && hiding == 11851);
  h.pixel_clock_khz = 0;
  CHECK(amd_dwb_hiding_time(h, &hiding) == S::BadArgument);
  h.pixel_clock_khz = 148500;
  h.dest_width = 0xFFFFFFFFu;
  h.dest_height = 0xFFFFFFFFu;
  CHECK(amd_dwb_hiding_time(h, &hiding) == S::BadArgument);
  // Dml 7.3.
  CHECK(amd_dwb_max_scaled_time(23703, 20000) == 3703 && amd_dwb_max_scaled_time(100, 200) == 0);
}

// ---------------------------------------------------------------------------------------------------------------- shapes

void test_shapes() {
  CHECK(amd_dwb_shape(navi10().version) == AmdDwbShape::Converter);
  CHECK(amd_dwb_shape(ip(2, 1, 0).version) == AmdDwbShape::Converter);
  CHECK(amd_dwb_shape(ip(3, 0, 0).version) == AmdDwbShape::FrameCapture);
  CHECK(amd_dwb_shape(ip(4, 0, 1).version) == AmdDwbShape::FrameCapture);
  CHECK(amd_dwb_shape(ip(1, 0, 0).version) == AmdDwbShape::None);
  CHECK(amd_dwb_shape(ip(2, 0, 3).version) == AmdDwbShape::None);
  CHECK(amd_dwb_shape(AmdDisplayVersion::Dcn60) == AmdDwbShape::None);
  // Refused before any write.
  const AmdDisplayIdentity none[] = {ip(1, 0, 0), ip(2, 0, 3), amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0x50, 0x67DF)};
  for (const AmdDisplayIdentity& id : none) {
    Rig rig(id);
    AmdDwb2Config c2;
    AmdDwb3Config c3;
    AmdWritebackSetup s;
    s.dcn2 = &c2;
    s.dcn3 = &c3;
    CHECK(rig.dwb.start(s) == S::NotSupported && rig.dwb.update(s) == S::NotSupported && rig.dwb.stop() == S::NotSupported);
    CHECK(rig.dwb.program_buffers(buffers()) == S::NotSupported && rig.dwb.enable(c2) == S::NotSupported && rig.dwb.enable(c3) == S::NotSupported);
    CHECK(rig.dwb.set_new_content(true) == S::NotSupported);
    CHECK(rig.mmio.writes().empty());
  }
}

// ---------------------------------------------------------------------------------------------------------------- MCIF_WB

void test_buffers(AmdDisplayIdentity id, bool dcn2) {
  Rig rig(id);
  AmdMcifWbBuffers b = buffers();
  b.sw_lock_mask = 0x3;
  CHECK(rig.dwb.program_buffers(b) == S::Ok);
  CHECK(rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrSwLock) == 3 && rig.get(Fd::McifWbBufmgrSwControl_McifWbBufAddrFenceEn) == 1);
  CHECK(rig.reg(R::McifWbBufAddrY, 1) == 0x12345678 && rig.reg(R::McifWbBufAddrYHigh, 1) == 0);
  CHECK(rig.reg(R::McifWbBufAddrY, 2) == 0x05000001 && rig.reg(R::McifWbBufAddrYHigh, 2) == 0x01);
  CHECK(rig.reg(R::McifWbBufAddrY, 3) == 0x1 && rig.reg(R::McifWbBufAddrY, 4) == 0x2);
  CHECK(rig.reg(R::McifWbBufAddrC, 1) == 0x20 && rig.writes(R::McifWbBufAddrCHigh, 4) == 1);
  CHECK(rig.get(Fd::McifWbBufLumaSize_McifWbBufLumaSize) == 30 * 1080 && rig.get(Fd::McifWbBufChromaSize_McifWbBufChromaSize) == 0);
  CHECK(rig.get(Fd::McifWbBufPitch_McifWbBufLumaPitch) == 30);
  // Order: lock, buffers, sizes, fence (same register as the lock), pitch.
  CHECK(rig.first(R::McifWbBufmgrSwControl) < rig.first(R::McifWbBufAddrY, 1) &&
        rig.last(R::McifWbBufAddrCHigh, 4) < rig.first(R::McifWbBufLumaSize) &&
        rig.first(R::McifWbBufChromaSize) < rig.last(R::McifWbBufmgrSwControl) && rig.last(R::McifWbBufmgrSwControl) < rig.first(R::McifWbBufPitch));
  if (dcn2) {
    CHECK(rig.writes(R::McifWbBufAddrYOffset, 3) == 1 && rig.writes(R::McifWbBufAddrCOffset, 4) == 1);
    CHECK(rig.get(Fd::McifWbWarmUpCntl_McifWbPitchSizeWarmup) == 0x10);
  } else {
    CHECK(rig.writes(R::McifWbWarmUpCntl) == 0);
  }
  // Bad arguments write nothing: an unaligned pitch, an address past 2^48, a pitch too wide for its field.
  rig.mmio.clear_log();
  AmdMcifWbBuffers bad = buffers();
  bad.luma_pitch = 1000;
  CHECK(rig.dwb.program_buffers(bad) == S::BadArgument);
  bad = buffers();
  bad.chroma[3] = 1ull << 48;
  CHECK(rig.dwb.program_buffers(bad) == S::BadArgument);
  bad = buffers();
  bad.luma_pitch = 0x10000 * 256u;
  CHECK(rig.dwb.program_buffers(bad) == S::BadArgument);
  bad = buffers();
  bad.dest_height = 0;
  CHECK(rig.dwb.program_buffers(bad) == S::BadArgument);
  bad = buffers();
  bad.luma[1] = 0xFF'FFFF'FFFF;   // rounds past 32 bits
  CHECK(rig.dwb.program_buffers(bad) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());

  CHECK(rig.dwb.enable_mcif(true) == S::Ok && rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrEnable) == 1);
  CHECK(rig.dwb.set_interrupts(true, false, true) == S::Ok && rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrSwIntEn) == 1 &&
        rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrSwSliceIntEn) == 0 && rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrSwOverrunIntEn) == 1);
}

// The watermark sets written by mask: value of each (mask, value) write of `reg`.
std::vector<std::pair<uint32_t, uint32_t>> sets(const Rig& rig, R reg, Fd mask, Fd value) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  for (const uint64_t w : rig.mmio.writes_to(rig.at(reg))) out.push_back({rig.take(mask, w), rig.take(value, w)});
  return out;
}

void test_arbitration_dcn2() {
  Rig rig(navi10());
  AmdMcifWbArbitration a;
  a.pixel_clock_khz = 148500;
  a.packing = AmdMcifWbPacking::Packed444;
  a.urgent_ns[0] = 3000; a.urgent_ns[1] = 3100; a.urgent_ns[2] = 3200; a.urgent_ns[3] = 3300;
  a.dram_change_ns[0] = 9000; a.dram_change_ns[1] = 9100; a.dram_change_ns[2] = 9200; a.dram_change_ns[3] = 9300;
  CHECK(rig.dwb.program_arbitration(a) == S::Ok);
  CHECK(rig.get(Fd::McifWbArbitrationControl_McifWbTimePerPixel) == 107);
  CHECK(rig.get(Fd::McifWbArbitrationControl_McifWbClientArbitrationSlice) == 2);
  CHECK(rig.get(Fd::McifWbBufmgrVceControl_McifWbBufmgrSliceSize) == 31);
  CHECK(rig.get(Fd::McifWbMultiLevelQosCtrl_MaxScaledTimeToUrgent) == 40264);
  // DCN 2: the urgent mask lives in MCIF_WB_SCLK_CHANGE and the p-state mask in MCIF_WB_NB_PSTATE_CONTROL, each set before its value.
  const std::vector<uint64_t> masks = rig.mmio.writes_to(rig.at(R::McifWbSclkChange));
  const std::vector<uint64_t> values = rig.mmio.writes_to(rig.at(R::McifWbWatermark));
  CHECK(masks.size() == 4 && values.size() == 4 && rig.take(Fd::McifWbSclkChange_McifWbCliWatermarkMask, masks[3]) == 3 &&
        rig.take(Fd::McifWbWatermark_McifWbCliWatermark, values[1]) == 3100);
  const std::vector<uint64_t> pmasks = rig.mmio.writes_to(rig.at(R::McifWbNbPstateControl));
  const std::vector<uint64_t> pvalues = rig.mmio.writes_to(rig.at(R::McifWbNbPstateLatencyWatermark));
  CHECK(pmasks.size() == 4 && pvalues.size() == 4 &&
        rig.take(Fd::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark, pvalues[2]) == 9200);
  CHECK(rig.first(R::McifWbSclkChange) < rig.first(R::McifWbWatermark) && rig.last(R::McifWbWatermark) < rig.first(R::McifWbNbPstateControl));
  CHECK(rig.writes(R::McifWbDramSpeedChangeDurationVbi) == 0);
  // The 64-bit packing is a DCN 3 format: refused before any write.
  rig.mmio.clear_log();
  a.packing = AmdMcifWbPacking::Bits64;
  CHECK(rig.dwb.program_arbitration(a) == S::BadArgument);
  a.packing = AmdMcifWbPacking::Packed444;
  a.pixel_clock_khz = 0;
  CHECK(rig.dwb.program_arbitration(a) == S::BadArgument);
  a.pixel_clock_khz = 10;   // 1.6 x 10^6: past the 10-bit field
  CHECK(rig.dwb.program_arbitration(a) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());
}

void test_arbitration_dcn3(AmdDisplayIdentity id) {
  Rig rig(id);
  AmdMcifWbArbitration a;
  a.pixel_clock_khz = 148500;
  a.packing = AmdMcifWbPacking::Bits32;
  for (uint32_t k = 0; k < 4; ++k) {
    a.urgent_ns[k] = 4000 + k;
    a.dram_change_ns[k] = 9000 + k;
  }
  a.dram_change_end_ns = 250000;   // 250 us
  a.reference_clock_khz = 100000;  // x 100 MHz = 25000
  CHECK(rig.dwb.program_arbitration(a) == S::Ok);
  CHECK(rig.get(Fd::McifWbArbitrationControl_McifWbTimePerPixel) == 430);
  CHECK(rig.get(Fd::McifWbMultiLevelQosCtrl_MaxScaledTimeToUrgent) == 150080 ||
        !rig.has(Fd::McifWbMultiLevelQosCtrl_MaxScaledTimeToUrgent));
  // DCN 3: masks inside the watermark registers.
  const auto urgent = sets(rig, R::McifWbWatermark, Fd::McifWbWatermark_McifWbCliWatermarkMask, Fd::McifWbWatermark_McifWbCliWatermark);
  CHECK(urgent.size() == 4 && urgent[0].first == 0 && urgent[0].second == 4000 && urgent[3].first == 3 && urgent[3].second == 4003);
  const auto pstate = sets(rig, R::McifWbNbPstateLatencyWatermark, Fd::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkMask,
                           Fd::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark);
  CHECK(pstate.size() == 4 && pstate[2].first == 2 && pstate[2].second == 9002);
  CHECK(rig.writes(R::McifWbSclkChange) == 0);
  if (rig.map.has(R::McifWbDramSpeedChangeDurationVbi, 0)) {
    CHECK(rig.get(Fd::McifWbDramSpeedChangeDurationVbi_McifWbDramSpeedChangeDurationVbi) == 25000);
    rig.mmio.clear_log();
    a.dram_change_end_ns = 1000000;   // 100000: past the 16-bit field
    CHECK(rig.dwb.program_arbitration(a) == S::BadArgument && rig.mmio.writes().empty());
  }
}

void test_arbitration_dcn401() {
  Rig rig(ip(4, 0, 1));
  AmdMcifWbArbitration a;
  a.pixel_clock_khz = 594000;
  a.urgent_ns[0] = 5000;
  a.urgent_ns[1] = 1;   // ignored: set A's value goes into all four
  a.dram_change_ns[0] = 12000;
  a.temp_read_ns = 7000;
  a.fclk_change_ns = 8000;
  a.max_scaled_time_ns = 3703;
  a.dram_change_end_ns = 250000;
  a.reference_clock_khz = 100000;
  CHECK(rig.dwb.program_arbitration(a) == S::Ok);
  const auto urgent = sets(rig, R::McifWbWatermark, Fd::McifWbWatermark_McifWbCliWatermarkMask, Fd::McifWbWatermark_McifWbCliWatermark);
  CHECK(urgent.size() == 4 && urgent[1].second == 5000 && urgent[3].second == 5000);
  const std::vector<uint64_t> p = rig.mmio.writes_to(rig.at(R::McifWbNbPstateLatencyWatermark));
  CHECK(p.size() == 8);
  if (p.size() == 8) {
    const Fd type = Fd::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkType;
    const Fd value = Fd::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark;
    CHECK(rig.take(type, p[0]) == 0 && rig.take(value, p[3]) == 12000);
    CHECK(rig.take(type, p[4]) == 1 && rig.take(value, p[4]) == 7000 && rig.take(value, p[5]) == 7000 && rig.take(value, p[6]) == 8000 &&
          rig.take(value, p[7]) == 8000);
  }
  CHECK(rig.get(Fd::McifWbMultiLevelQosCtrl_MaxScaledTimeToUrgent) == 3703);
  CHECK(rig.writes(R::McifWbDramSpeedChangeDurationVbi) == 0);
}

// ---------------------------------------------------------------------------------------------------------------- DCN 2 DWB

AmdDwb2Config dcn2_config() {
  AmdDwb2Config c;
  c.source.width = 1920;
  c.source.height = 1080;
  c.mode = AmdDwbScalerMode::Yuv420;
  c.dest_width = 1920;
  c.dest_height = 1080;
  c.out_10bpc = true;
  return c;
}

void test_dwb2(AmdDisplayIdentity id) {
  Rig rig(id);
  const AmdDwb2Config c = dcn2_config();
  CHECK(rig.dwb.enable(c) == S::Ok);
  CHECK(rig.get(Fd::WbEnable_WbEnable) == 1 && rig.get(Fd::CnvMode_CnvFrameCaptureEn) == 1 && rig.get(Fd::CnvMode_CnvOutBpc) == 1);
  CHECK(rig.get(Fd::CnvSourceSize_CnvSourceWidth) == 1920 && rig.get(Fd::CnvSourceSize_CnvSourceHeight) == 1080);
  CHECK(rig.get(Fd::CnvMode_CnvWindowCropEn) == 0 && rig.get(Fd::CnvMode_CnvEyeSelection) == 0);
  CHECK(rig.get(Fd::WbsclMode_WbsclMode) == 3 && rig.get(Fd::WbsclMode_WbsclOutBitDepth) == 1);
  CHECK(rig.get(Fd::WbsclDestSize_WbsclDestWidth) == 1920 && rig.get(Fd::WbsclDestSize_WbsclDestHeight) == 1080);
  CHECK(rig.get(Fd::WbsclRoundOffset_WbsclRoundOffsetYRgb) == 0x40 && rig.get(Fd::WbsclRoundOffset_WbsclRoundOffsetCbcr) == 0x200);
  CHECK(rig.get(Fd::WbsclClampYRgb_WbsclClampUpperYRgb) == 0x3FE && rig.get(Fd::WbsclClampCbcr_WbsclClampLowerCbcr) == 1);
  CHECK(rig.get(Fd::WbsclOutsidePixStrategy_WbsclOutsidePixStrategy) == 1);
  // Ratio 1.0 = 1 << 24 in 3.24; 4 taps: field 3.
  CHECK(rig.get(Fd::WbsclHorzFilterScaleRatio_WbsclHScaleRatio) == (1u << 24) && rig.get(Fd::WbsclVertFilterScaleRatio_WbsclVScaleRatio) == (1u << 24));
  CHECK(rig.get(Fd::WbsclTapControl_WbsclHNumOfTapsYRgb) == 3 && rig.get(Fd::WbsclTapControl_WbsclVNumOfTapsCbcr) == 3);
  // Luma init (1 + 5) / 2 - 4 = -1.0: INT 0x1F, FRAC 0. Horizontal chroma (2 + 5) / 2 - 4 + 1/4 = -0.25: INT 0x1F, FRAC 0x60000 << 5.
  CHECK(rig.get(Fd::WbsclHorzFilterInitYRgb_WbsclHInitIntYRgb) == 0x1F && rig.get(Fd::WbsclHorzFilterInitYRgb_WbsclHInitFracYRgb) == 0);
  CHECK(rig.get(Fd::WbsclHorzFilterInitCbcr_WbsclHInitIntCbcr) == 0x1F &&
        rig.get(Fd::WbsclHorzFilterInitCbcr_WbsclHInitFracCbcr) == (0x60000u << 5));
  // Interstitial vertical chroma: no quarter, -0.5: FRAC 0x40000 << 5.
  CHECK(rig.get(Fd::WbsclVertFilterInitCbcr_WbsclVInitFracCbcr) == (0x40000u << 5));
  // Coefficients: 4 filters x 9 stored phases x 2 pairs, the select before every data word.
  CHECK(rig.writes(R::WbsclCoefRamTapData) == 72 && rig.writes(R::WbsclCoefRamSelect) == 72);
  const std::vector<uint64_t> sel = rig.mmio.writes_to(rig.at(R::WbsclCoefRamSelect));
  if (sel.size() == 72) {
    CHECK(rig.take(Fd::WbsclCoefRamSelect_WbsclCoefRamFilterType, sel[0]) == 2 &&      // luma horizontal first
          rig.take(Fd::WbsclCoefRamSelect_WbsclCoefRamTapPairIdx, sel[1]) == 1 && rig.take(Fd::WbsclCoefRamSelect_WbsclCoefRamPhase, sel[2]) == 1 &&
          rig.take(Fd::WbsclCoefRamSelect_WbsclCoefRamFilterType, sel[18]) == 3 && rig.take(Fd::WbsclCoefRamSelect_WbsclCoefRamFilterType, sel[71]) == 1);
  }
  const std::vector<uint64_t> data = rig.mmio.writes_to(rig.at(R::WbsclCoefRamTapData));
  if (!data.empty()) {
    CHECK(rig.take(Fd::WbsclCoefRamTapData_WbsclCoefRamEvenTapCoefEn, data[0]) == 1 && rig.take(Fd::WbsclCoefRamTapData_WbsclCoefRamOddTapCoefEn, data[0]) == 1);
  }
  // Capture enable after the scaler, warm-up off last.
  CHECK(rig.last(R::WbsclCoefRamTapData) < rig.last(R::CnvMode) && rig.last(R::CnvMode) < rig.first(R::WbWarmUpModeCtl1));
  CHECK(rig.first(R::WbEnable) < rig.first(R::CnvSourceSize));
  bool on = false;
  CHECK(rig.dwb.enabled(&on) == S::Ok && on);

  // Update under the lock: taken and released; a lock already held is left held.
  rig.mmio.clear_log();
  AmdDwb2Config crop = c;
  crop.source.crop = true;
  crop.source.crop_x = 100;
  crop.source.crop_y = 50;
  crop.source.crop_width = 1280;
  crop.source.crop_height = 720;
  crop.dest_width = 1280;
  crop.dest_height = 720;
  crop.stereo.enabled = true;
  crop.stereo.type = 3;
  crop.stereo.eye = 2;
  crop.chroma_cosited = true;
  crop.h_taps_c = 2;
  CHECK(rig.dwb.update_dwb(crop) == S::Ok);
  const std::vector<uint64_t> lock = rig.mmio.writes_to(rig.at(R::CnvUpdate));
  CHECK(lock.size() == 2 && rig.take(Fd::CnvUpdate_CnvUpdateLock, lock[0]) == 1 && rig.take(Fd::CnvUpdate_CnvUpdateLock, lock[1]) == 0);
  CHECK(rig.get(Fd::CnvWindowStart_CnvWindowStartX) == 100 && rig.get(Fd::CnvWindowSize_CnvWindowHeight) == 720 &&
        rig.get(Fd::CnvMode_CnvWindowCropEn) == 1);
  CHECK(rig.get(Fd::CnvMode_CnvStereoType) == 3 && rig.get(Fd::CnvMode_CnvEyeSelection) == 2);
  CHECK(rig.get(Fd::WbsclTapControl_WbsclHNumOfTapsCbcr) == 1);
  // Co-sited vertical chroma gets the quarter: -0.25.
  CHECK(rig.get(Fd::WbsclVertFilterInitCbcr_WbsclVInitFracCbcr) == (0x60000u << 5));
  rig.set(Fd::CnvUpdate_CnvUpdateLock, 1);
  rig.mmio.clear_log();
  CHECK(rig.dwb.update_dwb(crop) == S::Ok && rig.writes(R::CnvUpdate) == 0 && rig.get(Fd::CnvUpdate_CnvUpdateLock) == 1);

  // Bad configurations write nothing.
  rig.mmio.clear_log();
  AmdDwb2Config bad = c;
  bad.dest_width = 1280;   // the DCN 2 DWB does not scale
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  bad = c;
  bad.v_taps = 6;          // no 16-phase table in the document
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  bad = crop;
  bad.source.crop_x = 1000;   // 1000 + 1280 > 1920
  CHECK(rig.dwb.update_dwb(bad) == S::BadArgument);
  bad = c;
  bad.source.capture_rate = 4;
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  bad = c;
  bad.stereo.enabled = true;
  bad.stereo.type = 1;
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  bad = c;
  bad.source.width = 0;
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());
  AmdDwb3Config wrong;
  CHECK(rig.dwb.enable(wrong) == S::NotSupported && rig.dwb.set_mpc_mux(1) == S::NotSupported && rig.dwb.program_output_gamma(AmdDisplayPwlProgram{}) == S::NotSupported);

  // Bypass: no scaler programming.
  Rig plain(id);
  AmdDwb2Config by = c;
  by.mode = AmdDwbScalerMode::Bypass444;
  by.dest_width = 0;
  CHECK(plain.dwb.enable(by) == S::Ok && plain.writes(R::WbsclCoefRamTapData) == 0 && plain.writes(R::WbsclDestSize) == 0 &&
        plain.get(Fd::WbsclMode_WbsclMode) == 0);

  // Disable: capture off, WB off, soft reset pulsed.
  rig.mmio.clear_log();
  CHECK(rig.dwb.disable() == S::Ok && rig.get(Fd::CnvMode_CnvFrameCaptureEn) == 0 && rig.get(Fd::WbEnable_WbEnable) == 0);
  const std::vector<uint64_t> reset = rig.mmio.writes_to(rig.at(R::WbSoftReset));
  CHECK(reset.size() == 2 && rig.take(Fd::WbSoftReset_WbSoftReset, reset[0]) == 1 && rig.take(Fd::WbSoftReset_WbSoftReset, reset[1]) == 0);
  CHECK(rig.first(R::CnvMode) < rig.first(R::WbEnable));
  CHECK(rig.dwb.set_new_content(true) == S::Ok && rig.get(Fd::CnvMode_CnvNewContent) == 1);
}

void test_sequence_dcn2() {
  Rig rig(navi10());
  const AmdDwb2Config c = dcn2_config();
  AmdWritebackSetup s;
  s.otg = 2;
  s.buffers = buffers();
  s.arbitration.pixel_clock_khz = 148500;
  s.arbitration.packing = AmdMcifWbPacking::Planar420;
  s.dcn2 = &c;
  CHECK(rig.dwb.start(s) == S::Ok);
  CHECK(rig.get(Fd::OptcDwbSourceSelect_OptcDwb0SourceSelect) == 2);
  // OTG source, buffers, arbitration, MCIF_WB enable, DWB enable.
  CHECK(rig.first(R::OptcDwbSourceSelect) < rig.first(R::McifWbBufAddrY, 1) && rig.first(R::McifWbBufPitch) < rig.first(R::McifWbArbitrationControl) &&
        rig.last(R::McifWbArbitrationControl) < rig.last(R::McifWbBufmgrSwControl) && rig.last(R::McifWbBufmgrSwControl) < rig.first(R::WbEnable));
  CHECK(rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrEnable) == 1 && rig.get(Fd::WbEnable_WbEnable) == 1);
  // A bad config refuses before the OTG select.
  Rig fresh(navi10());
  AmdDwb2Config bad = c;
  bad.h_taps = 1;
  s.dcn2 = &bad;
  CHECK(fresh.dwb.start(s) == S::BadArgument && fresh.mmio.writes().empty());
  s.dcn2 = nullptr;
  CHECK(fresh.dwb.start(s) == S::BadArgument && fresh.mmio.writes().empty());
  CHECK(fresh.dwb.set_source_otg(99) == S::BadArgument);
  // Stop: DWB off, then MCIF_WB off.
  rig.mmio.clear_log();
  CHECK(rig.dwb.stop() == S::Ok && rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrEnable) == 0 && rig.first(R::WbEnable) < rig.first(R::McifWbBufmgrSwControl));
}

// ---------------------------------------------------------------------------------------------------------------- DCN 3 DWB

AmdDisplayPwlProgram ogam_program() {
  AmdDisplayPwlProgram p;
  p.entries = 33;
  for (uint32_t k = 0; k < 32; ++k) {
    p.region_offset[k] = uint16_t(k);
    p.region_segments[k] = 0;
  }
  for (uint32_t c = 0; c < 3; ++c) {
    p.start_x[c] = 0x100 * (c + 1);
    p.start_slope[c] = 0x10 * (c + 1);
    p.end_x[c] = 0x200 + c;
    p.end_base[c] = 0x1000 + c;
    p.end_slope[c] = 0;
    for (uint32_t i = 0; i < p.entries; ++i) p.data[c][i] = i * 16 + c;
  }
  p.channels_equal = false;
  return p;
}

AmdDwb3Config dcn3_config() {
  AmdDwb3Config c;
  c.source.width = 3840;
  c.source.height = 2160;
  c.source.capture_rate = 1;
  return c;
}

void test_dwb3(AmdDisplayIdentity id) {
  Rig rig(id);
  AmdDwb3Config c = dcn3_config();
  AmdDisplayColorMatrix m{};
  for (uint32_t i = 0; i < 12; ++i) m.c[i] = int16_t(i + 1);
  const AmdDisplayPwlProgram gamma = ogam_program();
  c.gamut_remap = &m;
  c.output_gamma = &gamma;
  c.denorm = AmdDwbDenorm::Bpc8;
  c.out_max = 0x3FC;
  c.out_min = 4;
  c.stereo.enabled = true;
  c.stereo.eye = 1;
  c.stereo.polarity = true;
  CHECK(rig.dwb.enable(c) == S::Ok);
  CHECK(rig.get(Fd::DwbEnableClkCtrl_DwbEnable) == 1 && rig.get(Fd::FcModeCtrl_FcFrameCaptureEn) == 1);
  CHECK(rig.get(Fd::FcSourceSize_FcSourceWidth) == 3840 && rig.get(Fd::FcSourceSize_FcSourceHeight) == 2160);
  CHECK(rig.get(Fd::FcModeCtrl_FcFrameCaptureRate) == 1 && rig.get(Fd::FcModeCtrl_FcEyeSelection) == 1 && rig.get(Fd::FcModeCtrl_FcStereoEyePolarity) == 1);
  CHECK(rig.get(Fd::FcFlowCtrl_FcFirstPixelDelayCount) == 96);
  CHECK(rig.get(Fd::DwbHdrMultCoef_DwbHdrMultCoef) == 0x1F000);
  CHECK(rig.get(Fd::DwbOutCtrl_OutFormat) == 0 && rig.get(Fd::DwbOutCtrl_OutDenorm) == 1 && rig.get(Fd::DwbOutCtrl_OutMax) == 0x3FC &&
        rig.get(Fd::DwbOutCtrl_OutMin) == 4);
  // Gamut remap: from bypass set A, coefficients two per register (C11 low), mode 1.
  const AmdDisplayMatrixBlockRegs& g = kAmdDisplayMatrixBlocks[uint32_t(AmdDisplayMatrixBlock::DwbGamutRemap)];
  CHECK(rig.get(g.mode) == 1 && rig.laid(g.coef_a, 0) == 0x00020001u && rig.laid(g.coef_a, 5) == 0x000C000Bu);
  // Output gamma: from bypass bank B, mode 2 select 1; regions, start, slope and end at the DWB layout (B, G, R).
  CHECK(rig.get(Fd::DwbOgamControl_DwbOgamMode) == 2 && rig.get(Fd::DwbOgamControl_DwbOgamSelect) == 1);
  const uint32_t bank = kAmdDwbOgamBank;
  CHECK(rig.take(Fd::DwbOgamStartCntl_DwbOgamRamaExpRegionStartB, rig.laid(R::DwbOgamStartCntl, bank)) == 0x300);       // blue
  CHECK(rig.take(Fd::DwbOgamStartCntl_DwbOgamRamaExpRegionStartB, rig.laid(R::DwbOgamStartCntl, bank + 2)) == 0x100);   // red
  CHECK(rig.take(Fd::DwbOgamStartSlopeCntl_DwbOgamRamaExpRegionStartSlopeB, rig.laid(R::DwbOgamStartCntl, bank + kAmdDwbOgamStartSlope)) == 0x30);
  CHECK(rig.take(Fd::DwbOgamStartSlopeCntl_DwbOgamRamaExpRegionStartSlopeB,
                 rig.laid(R::DwbOgamStartCntl, bank + kAmdDwbOgamStartSlope + 2 * kAmdDwbOgamStartStride)) == 0x10);
  CHECK(rig.take(Fd::DwbOgamEndCntl1_DwbOgamRamaExpRegionEndBaseB, rig.laid(R::DwbOgamStartCntl, bank + kAmdDwbOgamEnd1 + kAmdDwbOgamEndStride)) == 0x1001);
  CHECK(rig.take(Fd::DwbOgamEndCntl2_DwbOgamRamaExpRegionEndB, rig.laid(R::DwbOgamStartCntl, bank + kAmdDwbOgamEnd2)) == 0x202);
  const uint64_t pair3 = rig.laid(R::DwbOgamStartCntl, bank + kAmdDwbOgamRegion + 3);
  CHECK(rig.take(Fd::DwbOgamRegion_DwbOgamRamaExpRegion0LutOffset, pair3) == 6 && rig.take(Fd::DwbOgamRegion_DwbOgamRamaExpRegion1LutOffset, pair3) == 7);
  CHECK(rig.laid(R::DwbOgamStartCntl, kAmdDwbOgamRegion + 3) == 0);   // bank A untouched
  // Data: three passes (red mask 4, green 2, blue 1) of 33 entries.
  const std::vector<uint64_t> data = rig.mmio.writes_to(rig.at(R::DwbOgamLutData));
  CHECK(data.size() == 99 && data.size() == 99 && rig.take(Fd::DwbOgamLutData_DwbOgamLutData, data[33]) == 1 &&
        rig.take(Fd::DwbOgamLutData_DwbOgamLutData, data[98]) == 32 * 16 + 2);
  std::vector<uint32_t> masks;
  for (const uint64_t w : rig.mmio.writes_to(rig.at(R::DwbOgamLutControl))) masks.push_back(rig.take(Fd::DwbOgamLutControl_DwbOgamLutWriteColorMask, w));
  CHECK(masks.size() == 4 && masks[0] == 7 && masks[1] == 4 && masks[2] == 2 && masks[3] == 1);
  CHECK(rig.take(Fd::DwbOgamLutControl_DwbOgamLutHostSel, rig.mmio.writes_to(rig.at(R::DwbOgamLutControl))[0]) == 1);
  // Order: enable, frame capture, colour, capture enable last but one.
  CHECK(rig.first(R::DwbEnableClkCtrl) < rig.first(R::FcSourceSize) && rig.last(R::DwbOgamControl) < rig.last(R::DwbOutCtrl) &&
        rig.last(R::DwbOutCtrl) < rig.last(R::FcModeCtrl) && rig.last(R::FcModeCtrl) < rig.first(R::FcFlowCtrl));

  // RAM B in use: the next load takes A; equal channels go in one pass with mask 7.
  rig.set(Fd::DwbOgamControl_DwbOgamModeCurrent, 2);
  rig.set(Fd::DwbOgamControl_DwbOgamSelectCurrent, 1);
  rig.mmio.clear_log();
  AmdDisplayPwlProgram same = gamma;
  same.channels_equal = true;
  CHECK(rig.dwb.program_output_gamma(same) == S::Ok && rig.get(Fd::DwbOgamControl_DwbOgamSelect) == 0 && rig.writes(R::DwbOgamLutData) == 33);
  CHECK(rig.take(Fd::DwbOgamStartCntl_DwbOgamRamaExpRegionStartB, rig.laid(R::DwbOgamStartCntl, 0)) == 0x300);
  // A value too wide for the LUT is refused before any write.
  rig.mmio.clear_log();
  AmdDisplayPwlProgram wide = gamma;
  wide.data[1][7] = 1u << 20;
  CHECK(rig.dwb.program_output_gamma(wide) == S::BadArgument);
  wide = gamma;
  wide.entries = 1;
  CHECK(rig.dwb.program_output_gamma(wide) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());

  // Update under DWB_UPDATE_LOCK, colour bypassed, 64-bit output (no denorm write).
  rig.mmio.clear_log();
  AmdDwb3Config upd = dcn3_config();
  upd.format = AmdDwbOutFormat::Rgba64;
  upd.source.crop = true;
  upd.source.crop_x = 8;
  upd.source.crop_y = 8;
  upd.source.crop_width = 1920;
  upd.source.crop_height = 1080;
  CHECK(rig.dwb.update_dwb(upd) == S::Ok);
  const std::vector<uint64_t> lock = rig.mmio.writes_to(rig.at(R::DwbUpdateCtrl));
  CHECK(lock.size() == 2 && rig.take(Fd::DwbUpdateCtrl_DwbUpdateLock, lock[0]) == 1 && rig.take(Fd::DwbUpdateCtrl_DwbUpdateLock, lock[1]) == 0);
  CHECK(rig.get(Fd::DwbOgamControl_DwbOgamMode) == 0 && rig.get(g.mode) == 0 && rig.get(Fd::DwbOutCtrl_OutFormat) == 3);
  CHECK(rig.get(Fd::DwbOutCtrl_OutDenorm) == 1);   // left from before: 64-bit formats do not use it
  CHECK(rig.get(Fd::FcWindowStart_FcWindowStartX) == 8 && rig.get(Fd::FcWindowSize_FcWindowWidth) == 1920 && rig.get(Fd::FcModeCtrl_FcWindowCropEn) == 1);
  CHECK(rig.get(Fd::FcModeCtrl_FcEyeSelection) == 0);

  // Bad configurations write nothing.
  rig.mmio.clear_log();
  AmdDwb3Config bad = dcn3_config();
  bad.hdr_multiplier = 1u << 19;
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  bad = dcn3_config();
  bad.out_min = 0x200;
  bad.out_max = 0x100;
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  bad = dcn3_config();
  bad.stereo.enabled = true;
  bad.stereo.eye = 3;
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  bad = dcn3_config();
  bad.output_gamma = &wide;   // one entry
  CHECK(rig.dwb.enable(bad) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());
  AmdDwb2Config wrong;
  CHECK(rig.dwb.enable(wrong) == S::NotSupported && rig.dwb.set_source_otg(0) == S::NotSupported);

  // Disable: capture off, then the DWB.
  rig.mmio.clear_log();
  CHECK(rig.dwb.disable() == S::Ok && rig.get(Fd::FcModeCtrl_FcFrameCaptureEn) == 0 && rig.get(Fd::DwbEnableClkCtrl_DwbEnable) == 0 &&
        rig.first(R::FcModeCtrl) < rig.first(R::DwbEnableClkCtrl));
  bool on = true;
  CHECK(rig.dwb.enabled(&on) == S::Ok && !on);
  CHECK(rig.dwb.set_new_content(true) == S::Ok && rig.get(Fd::FcModeCtrl_FcNewContent) == 1);
  CHECK(rig.dwb.set_mpc_mux(0x10) == S::BadArgument);
}

void test_warm_up() {
  Rig rig(ip(3, 0, 0));
  AmdMcifWbBuffers b = buffers();
  AmdDwbWarmUp w;
  // VMID 0 and EFC/DRC skip it.
  CHECK(rig.dwb.warm_up(w, b) == S::Ok && rig.mmio.writes().empty());
  w.vmid = 3;
  w.efc_or_drc = true;
  CHECK(rig.dwb.warm_up(w, b) == S::Ok && rig.mmio.writes().empty());
  w.efc_or_drc = false;
  // The interrupt status is set: every buffer is warmed, acknowledged and turned off.
  rig.set(Fd::MmhubbubWarmupControlStatus_MmhubbubWarmupSwIntStatus, 1);
  CHECK(rig.dwb.warm_up(w, b) == S::Ok);
  CHECK(rig.writes(R::MmhubbubWarmupBaseAddrLow) == 4 && rig.writes(R::MmhubbubWarmupAddrRegion) == 4);
  const std::vector<uint64_t> low = rig.mmio.writes_to(rig.at(R::MmhubbubWarmupBaseAddrLow));
  const std::vector<uint64_t> high = rig.mmio.writes_to(rig.at(R::MmhubbubWarmupBaseAddrHigh));
  CHECK(low[0] == (0x12'3456'7800ull >> 5) && high[1] == ((0x0105'0000'0100ull >> 5) >> 32) && low[1] == uint32_t(0x0105'0000'0100ull >> 5));
  CHECK(rig.mmio.writes_to(rig.at(R::MmhubbubWarmupAddrRegion))[0] == (30u * 256u * 1080u) >> 5);
  const std::vector<uint64_t> ctl = rig.mmio.writes_to(rig.at(R::MmhubbubWarmupControlStatus));
  CHECK(ctl.size() == 12 && rig.take(Fd::MmhubbubWarmupControlStatus_MmhubbubWarmupEn, ctl[0]) == 1 &&
        rig.take(Fd::MmhubbubWarmupControlStatus_MmhubbubWarmupSwIntEn, ctl[0]) == 1 &&
        rig.take(Fd::MmhubbubWarmupControlStatus_MmhubbubWarmupIncAddr, ctl[0]) == 4096 >> 5 &&
        rig.take(Fd::MmhubbubWarmupControlStatus_MmhubbubWarmupSwIntAck, ctl[1]) == 1 &&
        rig.take(Fd::MmhubbubWarmupControlStatus_MmhubbubWarmupEn, ctl[2]) == 0);
  // One caller region with its own increment.
  rig.mmio.clear_log();
  w.per_buffer = false;
  w.region_start = 0x4000'0000;
  w.region_size = 0x10'0000;
  w.region_increment = 0x1'0000;
  CHECK(rig.dwb.warm_up(w, b) == S::Ok && rig.writes(R::MmhubbubWarmupBaseAddrLow) == 1 &&
        rig.get(Fd::MmhubbubWarmupAddrRegion_MmhubbubWarmupAddrRegion) == 0x8000);
  w.region_size = 0;
  rig.mmio.clear_log();
  CHECK(rig.dwb.warm_up(w, b) == S::BadArgument && rig.mmio.writes().empty());
  // No interrupt: Timeout after 20 us x 100, the warm-up turned off anyway.
  Rig slow(ip(3, 0, 0));
  w.per_buffer = true;
  CHECK(slow.dwb.warm_up(w, b) == S::Timeout && slow.time.total_delay_us() >= 2000 &&
        slow.get(Fd::MmhubbubWarmupControlStatus_MmhubbubWarmupEn) == 0 && slow.writes(R::MmhubbubWarmupBaseAddrLow) == 1);
  // DCN 2 has no warm-up engine of this kind.
  Rig n10(navi10());
  CHECK(n10.dwb.warm_up(w, b) == S::NotSupported);
}

void test_sequence_dcn3(AmdDisplayIdentity id) {
  Rig rig(id);
  const AmdDwb3Config c = dcn3_config();
  AmdWritebackSetup s;
  s.mpcc = 5;
  s.buffers = buffers();
  s.arbitration.pixel_clock_khz = 148500;
  s.arbitration.packing = AmdMcifWbPacking::Bits32;
  s.arbitration.max_scaled_time_ns = 100;
  s.dcn3 = &c;
  CHECK(rig.dwb.start(s) == S::Ok);
  CHECK(rig.get(Fd::MpcDwbMux_MpcDwbNMux) == 5 && rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrEnable) == 1 &&
        rig.get(Fd::DwbEnableClkCtrl_DwbEnable) == 1);
  // MPC mux, buffers, arbitration, MCIF_WB enable, DWB enable.
  CHECK(rig.first(R::MpcDwbMux) < rig.first(R::McifWbBufAddrY, 1) && rig.first(R::McifWbBufPitch) < rig.first(R::McifWbArbitrationControl) &&
        rig.last(R::McifWbArbitrationControl) < rig.last(R::McifWbBufmgrSwControl) &&
        rig.last(R::McifWbBufmgrSwControl) < rig.first(R::DwbEnableClkCtrl));
  rig.mmio.clear_log();
  s.mpcc = 6;
  CHECK(rig.dwb.update(s) == S::Ok && rig.get(Fd::MpcDwbMux_MpcDwbNMux) == 6 && rig.writes(R::DwbUpdateCtrl) == 2 &&
        rig.first(R::MpcDwbMux) < rig.first(R::DwbUpdateCtrl));
  rig.mmio.clear_log();
  CHECK(rig.dwb.stop() == S::Ok && rig.get(Fd::MpcDwbMux_MpcDwbNMux) == 0xF && rig.get(Fd::McifWbBufmgrSwControl_McifWbBufmgrEnable) == 0 &&
        rig.first(R::DwbEnableClkCtrl) < rig.first(R::McifWbBufmgrSwControl) && rig.last(R::McifWbBufmgrSwControl) < rig.first(R::MpcDwbMux));
  s.dcn3 = nullptr;
  CHECK(rig.dwb.start(s) == S::BadArgument);
}

}  // namespace

int main() {
  test_arithmetic();
  test_shapes();
  test_buffers(navi10(), true);
  test_buffers(ip(2, 1, 0), true);
  test_buffers(ip(3, 0, 0), false);
  test_buffers(ip(3, 2, 0), false);
  test_arbitration_dcn2();
  test_arbitration_dcn3(ip(3, 0, 0));
  test_arbitration_dcn3(ip(3, 1, 4));
  test_arbitration_dcn3(ip(3, 2, 0));
  test_arbitration_dcn401();
  test_dwb2(navi10());
  test_dwb2(ip(2, 1, 0));
  test_sequence_dcn2();
  test_dwb3(ip(3, 0, 0));
  test_dwb3(ip(3, 1, 4));
  test_dwb3(ip(3, 2, 0));
  test_dwb3(ip(3, 5, 0));
  test_dwb3(ip(4, 0, 1));
  test_warm_up();
  test_sequence_dcn3(ip(3, 0, 0));
  test_sequence_dcn3(ip(4, 0, 1));
  if (g_failed != 0) {
    printf("AmdDisplayDwbTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDwbTest: all passed\n");
  return 0;
}
