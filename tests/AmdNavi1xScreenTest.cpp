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

// Host test of the Navi 1x screen (AmdNavi1xScreen, AmdNavi1xScanout; Navi1x.md 12, DisplayCore.md 7.3 and 11.6): the scan-out plan of a
// mode (exact DLG values, every refusal), the DDC line of a gpio_pin_lut entry, and the screen on a register model of the DCN 2.0 block
// with a started AmdNavi1xDisplayEngine, a register-level AUX engine with a DP sink (DPCD and EDID over I2C-over-AUX), a fake DDC line
// (HDMI/DVI EDID) and drive control, a recording VBIOS and SMU: the DP display lit (clocks, DENTIST, DLG/TTU and watermark registers,
// the VBIOS pixel clock and transmitter, the link trained with the drive settings, NumOfDisplays), drawing copied to the surface by
// present(), the connectors and modes, detach and relight, the HDMI connector with a DVI sink, the DMT fallback, a corrupt EDID, hot
// plug, every failure path (no sink, training, pixel clock, SMU, DENTIST, bad attachment, small surface, DDC failures, panels), and
// threads drawing and presenting against refreshes and mode changes.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "FakeAmdDisplayAux.hpp"
#include "FakeAmdDisplayVbios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xScreen.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi1x;
using namespace hardware::amd_display;
using namespace drivertest;
using amd_display_test::FakeAmdDisplayVbios;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using amd_fw::SmuStatus;

class TestAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override { return take() ? malloc(size ? size : 1) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!take()) return nullptr;
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override { free(p); }
  std::atomic<int64_t> fail_at{-1};
  std::atomic<int64_t> count{0};

 private:
  bool take() { return fail_at < 0 || count++ < fail_at; }
};

IpLayout layout() {
  IpLayout l;
  BlockLayout& dcn = l[Block::kDcn];
  dcn.present = true;
  dcn.version.major = 2;
  dcn.base_count = 4;
  dcn.base[0] = 0x0012;
  dcn.base[1] = 0x00C0;
  dcn.base[2] = 0x34C0;
  dcn.base[3] = 0x9000;
  return l;
}

class FakeSmu final : public IAmdNavi1xDisplaySmu {
 public:
  SmuStatus hard_min_status = SmuStatus::Ok, count_status = SmuStatus::Ok;
  std::vector<std::pair<DisplaySmuClock, uint32_t>> minima;
  std::vector<uint32_t> counts;
  SmuStatus display_clocks(DisplaySmuClocks* out) override {
    DisplaySmuClocks c;
    c.memory_levels = 2;
    c.memory_level_khz[0] = 500000;
    c.memory_level_khz[1] = 875000;
    c.have_maxima = true;
    c.max_dcfclk_khz = 1200000;
    c.max_socclk_khz = 1200000;
    c.max_dispclk_khz = 1284000;
    c.max_phyclk_khz = 810000;
    c.max_memclk_khz = 875000;
    *out = c;
    return SmuStatus::Ok;
  }
  SmuStatus write_watermarks(ConstByteView) override { return SmuStatus::Ok; }
  SmuStatus display_hard_min(DisplaySmuClock clock, uint32_t mhz) override {
    minima.push_back({clock, mhz});
    return hard_min_status;
  }
  SmuStatus display_count(uint32_t displays) override {
    counts.push_back(displays);
    return count_status;
  }
};

// The DDC line of the HDMI/DVI links (an EDID EEPROM at 0x50) and the drive settings.
class FakeLinkControl final : public IAmdNavi1xDisplayLinkControl {
 public:
  std::vector<uint8_t> edid;     // empty: nobody answers
  bool fail = false, drive_fail = false;
  std::vector<uint8_t> drives;
  uint32_t transfers = 0;
  bool ddc_transfer(uint8_t ddc_id, ArrayView<II2cBus::Message> messages) override {
    ++transfers;
    last_ddc = ddc_id;
    if (fail || edid.empty()) return false;
    for (II2cBus::Message& m : messages) {
      if (m.address == 0x30) continue;   // segment pointer: one segment here
      if (m.address != 0x50) return false;
      if (!m.read) {
        if (m.data.size() >= 1) offset_ = m.data[0];
        continue;
      }
      for (uint64_t i = 0; i < m.data.size(); ++i) m.data[i] = edid[(offset_ + i) % edid.size()];
      offset_ += static_cast<uint32_t>(m.data.size());
    }
    return true;
  }
  bool set_drive(const AmdVbiosTransmitter& t, uint8_t lane_set) override {
    drive_lanes = t.lanes;
    drives.push_back(lane_set);
    return !drive_fail;
  }
  uint8_t last_ddc = 0xFF;
  uint8_t drive_lanes = 0;

 private:
  uint32_t offset_ = 0;
};

// A 128-byte EDID 1.4 base block, digital, with one detailed timing (1920x1080 at 148.5 MHz, CEA-861 1080p60) and three dummy descriptors.
std::vector<uint8_t> edid_1080p() {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x06; e[9] = 0x10;   // manufacturer
  e[18] = 1; e[19] = 4;       // EDID 1.4
  e[20] = 0xA5;               // digital, 8 bpc, DisplayPort
  const uint8_t dtd[18] = {0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58, 0x2C, 0x45, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E};
  for (int i = 0; i < 18; ++i) e[54 + i] = dtd[i];
  for (int d = 1; d < 4; ++d) e[54 + d * 18 + 3] = 0x10;   // dummy descriptors
  uint32_t sum = 0;
  for (int i = 0; i < 127; ++i) sum += e[i];
  e[127] = static_cast<uint8_t>(0x100 - (sum & 0xFF));
  return e;
}

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  FakeAmdDisplayVbios vbios;
  FakeSmu smu;
  FakeLinkControl control;
  TestAllocator allocator;
  DisplayIdentity identity;
  std::unique_ptr<AmdNavi1xDisplayEngine> engine;
  std::unique_ptr<FakeAmdDisplayAux> aux;
  std::map<uint64_t, std::vector<std::pair<Fd, Fd>>> mirrors;
  DisplayLinks links;
  DisplayEngineSetup setup;
  std::vector<uint8_t> surface;
  ScreenAttachment attachment;
  bool ok = false;

  Rig() {
    ok = display_identity(chip_info(Chip::kNavi10), layout(), 0x731F, external_revision(chip_info(Chip::kNavi10), 0), &identity) == S::Ok;
    if (!ok) return;
    engine = std::make_unique<AmdNavi1xDisplayEngine>(mmio, time, identity, vbios);
    AmdDisplayRegisterMap& map = engine->registers();
    for (uint32_t i = 0; i < 6; ++i) {
      mirror(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, Fd::OtgMasterUpdateLock_UpdateLockStatus, i);
      mirror(Fd::OtgBlankControl_OtgBlankDataEn, Fd::OtgBlankControl_OtgCurrentBlankState, i);
      mirror(Fd::OtgClockControl_OtgClockEn, Fd::OtgClockControl_OtgClockOn, i);
      mirror(Fd::OptcInputClockControl_OptcInputClkEn, Fd::OptcInputClockControl_OptcInputClkOn, i);
      mirror(Fd::DigFifoCtrl0_DigFifoReset, Fd::DigFifoCtrl0_DigFifoResetDone, i);
      mirror(Fd::DpStreamEncRampFifo_FifoReset, Fd::DpStreamEncRampFifo_FifoResetDone, i);
      if (has(Fd::MpccStatus_MpccIdle, i)) set(Fd::MpccStatus_MpccIdle, 1, i);
      if (has(Fd::MpccStatus_MpccDisabled, i)) set(Fd::MpccStatus_MpccDisabled, 1, i);
      for (Fd f : {Fd::MpccTopSel_MpccTopSel, Fd::MpccBotSel_MpccBotSel, Fd::MpccOppId_MpccOppId, Fd::MpcOutMux_MpcOutMux}) {
        if (has(f, i)) set(f, 0xF, i);
      }
      if (has(Fd::DchubpCntl_HubpNoOutstandingReq, i)) set(Fd::DchubpCntl_HubpNoOutstandingReq, 1, i);
    }
    const Fd gate = map.has_field(Fd::DomainPgConfig_DomainNPowerGate) ? Fd::DomainPgConfig_DomainNPowerGate : Fd::DomainPgConfig_DomainPowerGate;
    const Fd pg = map.has_field(Fd::DomainPgStatus_DomainNPgfsmPwrStatus) ? Fd::DomainPgStatus_DomainNPgfsmPwrStatus
                                                                         : Fd::DomainPgStatus_DomainPgfsmPwrStatus;
    for (uint32_t d = 0; d < 32 && map.has_field(gate); ++d) {
      uint64_t config = 0, status = 0;
      if (!map.offset(R::DomainPgConfig, d, &config) || !map.offset(R::DomainPgStatus, d, &status)) continue;
      const uint32_t bit = map.field(gate).mask(), off = map.field(pg).place(2);
      mmio.define(config).on_write([this, status, bit, off](uint64_t v) { mmio.poke(status, (v & bit) != 0 ? off : 0); });
    }
    for (auto& entry : mirrors) {
      const uint64_t offset = entry.first;
      mmio.define(offset).on_write([this, offset](uint64_t v) {
        AmdDisplayRegisterMap& m = engine->registers();
        for (const auto& [from, to] : mirrors[offset]) mmio.poke_bits(offset, m.field(to).place(m.field(from).take(uint32_t(v))), m.field(to).mask());
      });
    }
    if (has(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable)) set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable, 1);
    set(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0x10);
    set(Fd::DentistDispclkCntl_DentistDispclkChgDone, 1);
    set(Fd::DentistDispclkCntl_DentistDppclkChgDone, 1);
    // Three links: DP on PHY A (HPD 1, AUX 1), HDMI on PHY D (HPD 4, DDC id 0x93), eDP on PHY E (HPD 5).
    links.count = 3;
    DisplayLink& dp = links.links[0];
    dp.transmitter.transmitter = dp.transmitter.dig = 0;
    dp.transmitter.hpd = 0;
    dp.transmitter.connector_object_id = 0x3113;
    dp.has_hpd = true;
    dp.has_ddc = dp.has_aux = true;
    dp.aux = 0;
    dp.connector = amd_atom::AtomConnectorType::DisplayPort;
    DisplayLink& hdmi = links.links[1];
    hdmi.transmitter.transmitter = hdmi.transmitter.dig = 3;
    hdmi.transmitter.hpd = 3;
    hdmi.transmitter.mode = AmdVbiosEncoderMode::Hdmi;
    hdmi.has_hpd = true;
    hdmi.has_ddc = hdmi.has_aux = true;
    hdmi.ddc_id = 0x93;
    hdmi.aux = 3;
    hdmi.connector = amd_atom::AtomConnectorType::HdmiA;
    DisplayLink& edp = links.links[2];
    edp.transmitter.transmitter = edp.transmitter.dig = 4;
    edp.transmitter.hpd = 4;
    edp.has_hpd = true;
    edp.internal = true;
    edp.connector = amd_atom::AtomConnectorType::Edp;
    setup.chip = &chip_info(Chip::kNavi10);
    setup.crystal_khz = 27000;
    setup.dentist_vco_khz = 3600000;
    setup.links = &links;
    setup.smu = &smu;
    DisplayEngineReport report;
    ok = engine->start(setup, &report) == S::Ok;
    if (!ok) {
      printf("  engine start: step %s status %u\n", display_step_name(report.failed), unsigned(report.status));
      return;
    }
    aux = std::make_unique<FakeAmdDisplayAux>(mmio, engine->registers(), 0);
    surface.assign(kScanoutSurfaceBytes, 0xEE);
    attachment.engine = engine.get();
    attachment.vbios = &vbios;
    attachment.links_control = &control;
    attachment.smu = &smu;
    attachment.links = &links;
    attachment.dccg_reference_khz = 27000;
    attachment.dentist_vco_khz = 3600000;
    attachment.memory.surface = ByteView(surface.data(), surface.size());
    attachment.memory.surface_mc = 0x0000008000400000ull;
    attachment.memory.bus_address = 0xE0400000ull;
    attachment.memory.vram_bytes = 8ull << 30;
    attachment.memory.has_pci = true;
    attachment.memory.pci.bus = 3;
  }
  // A DP sink on HPD 1: DPCD 1.2, HBR, four lanes, 8b/10b; its lanes report training done at once; the EDID over I2C-over-AUX.
  void plug_dp(bool with_edid = true) {
    set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 0);
    std::vector<uint8_t>& d = aux->dpcd_;
    d[0x000] = 0x12; d[0x001] = 0x0A; d[0x002] = 0x84; d[0x003] = 0x01; d[0x006] = 0x01;
    d[0x202] = 0x77; d[0x203] = 0x77; d[0x204] = 0x01;
    if (with_edid) aux->edid_ = edid_1080p();
    else aux->edid_.assign(256, 0);
  }
  void plug_hdmi(bool with_edid = true) {
    set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 3);
    if (with_edid) control.edid = edid_1080p();
  }
  void mirror(Fd from, Fd to, uint32_t instance) {
    if (has(from, instance) && has(to, instance)) mirrors[at(from, instance)].push_back({from, to});
  }
  bool has(Fd f, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return engine->registers().has_field(f) && engine->registers().offset(kAmdDisplayFieldRegister[uint32_t(f)], instance, &offset);
  }
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return engine->registers().offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return engine->registers().field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) {
    mmio.poke_bits(at(f, instance), engine->registers().field(f).place(v), engine->registers().field(f).mask());
  }
  bool called(const std::string& prefix) const {
    for (const std::string& c : vbios.calls) {
      if (c.compare(0, prefix.size(), prefix) == 0) return true;
    }
    return false;
  }
};

CrtcMode mode_1080p() { return CrtcMode{148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false, false, false, false}; }

const DisplayBoundingBox& box_navi10() {
  static const Optional<DisplayBoundingBox> box = display_default_bounding_box(chip_info(Chip::kNavi10));
  return *box;
}

// ------------------------------------------------------------------------------------------------------------------- the plan

void test_plan() {
  CHECK(scanout_pitch(1920) == 1920 && scanout_pitch(1366) == 1408 && scanout_pitch(1) == 64 && scanout_pitch(0) == 0 && scanout_pitch(4097) == 0);
  CHECK(scanout_refresh_millihz(mode_1080p()) == 60000);
  CHECK(scanout_refresh_millihz(CrtcMode{}) == 0);

  ScanoutClocks clocks;
  clocks.pixel_khz = 148500;
  clocks.refclk_khz = 100000;
  clocks.dispclk_khz = 180000;
  clocks.dppclk_khz = 180000;
  ScanoutPlan plan;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), mode_1080p(), AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kOk);
  const AmdDisplayTiming& t = plan.timing;
  CHECK(t.h_total == 2200 && t.h_active == 1920 && t.h_front_porch == 88 && t.h_sync_width == 44);
  CHECK(t.v_total == 1125 && t.v_active == 1080 && t.v_front_porch == 4 && t.v_sync_width == 5 && t.signal == AmdDisplaySignal::DisplayPort);
  CHECK(plan.pitch == 1920);
  // Global sync: VSTARTUP one line short of the blank, VUPDATE a quarter line in; width (14 deep-sleep cycles at 8 MHz + 12 DPPCLK +
  // 8 x (2 DPPCLK + 3 DISPCLK)) = 1750 + 66.7 + 222.2 ns = 2038.9 ns = 303 pixels; VREADY max(150 DPPCLK, 222.2 + 2500 + 55.6 ns) = 413 px.
  CHECK(plan.sync.vstartup_start == 44 && plan.sync.vupdate_offset == 550);
  CHECK(plan.sync.vupdate_width == 303);
  CHECK(plan.sync.vready_offset == 413);
  const AmdDisplayDlgTtu& d = plan.dlg;
  CHECK(d.ref_freq_to_pix_freq == uint32_t((uint64_t{100000} << 19) / 148500));
  CHECK(d.refcyc_per_htotal == uint32_t(uint64_t{100000} * 2200 * 256 / 148500));
  AmdDisplayOtgTimingValues otg;
  CHECK(amd_display_otg_timing_values(AmdDisplayVersion::Dcn20, t, plan.sync, &otg) == S::Ok);
  CHECK(d.refcyc_h_blank_end == otg.h_blank_end * 100000u / 148500u && d.dlg_v_blank_end == otg.v_blank_end);
  CHECK(d.min_dst_y_next_start == otg.v_blank_start * 4);
  // Pipeline delay: 101 DPPCLK + 87 DISPCLK cycles = 1044.4 ns = 156 pixels: no whole line, 156 x 100/148.5 = 105 reference cycles.
  CHECK(d.dst_y_after_scaler == 0 && d.refcyc_x_after_scaler == 105);
  CHECK(d.dst_y_prefetch == 43 * 4 && d.vratio_prefetch == (1u << 19) && d.vratio_prefetch_c == 0);
  CHECK(d.refcyc_per_line_delivery_l == 1920u * 100000u / 148500u && d.refcyc_per_line_delivery_pre_l == d.refcyc_per_line_delivery_l);
  CHECK(d.surface[0].refcyc_per_req_delivery == uint32_t((uint64_t{64} * 100000 << 10) / 148500) && d.surface[0].qos_level_fixed == 8);
  CHECK(d.qos_level_high_wm == 2200u * 4 * 100000 / 148500 && d.qos_level_low_wm == 0 && d.qos_level_flip == 14);
  CHECK(d.min_ttu_vblank == uint32_t(uint64_t{45} * 2200 * 100000 / 148500) && d.dst_y_delta_drq_limit == 0x7FFF);
  CHECK(d.luma.chunk_size == 3 && d.luma.meta_chunk_size == 1 && d.luma.swath_height == 0 && d.dst_y_per_vm_vblank == 0);
  // The same values go into the registers without a field overflow.
  {
    RegisterModel mmio{"dcn", 0x1000000};
    AmdDisplayIdentity id = amd_display_identify_by_ip(2, 0, 0, 0, 0, 0);
    AmdDisplayRegisterMap map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id));
    CHECK(amd_display_program_dlg_ttu(map, 0, d) == S::Ok);
    uint32_t v = 0;
    CHECK(map.read_field(Fd::DlgRefFreqToPixFreq_RefFreqToPixFreq, 0, &v) && v == d.ref_freq_to_pix_freq);
    CHECK(map.read_field(Fd::DlgPrefetchSettings_DstYPrefetch, 0, &v) && v == 172);
  }
  // A long blank caps the prefetch at 63.75 lines.
  CrtcMode tall = mode_1080p();
  tall.v_total = 1200;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), tall, AmdDisplaySignal::Hdmi, clocks, &plan) == ScanoutStatus::kOk &&
        plan.dlg.dst_y_prefetch == 255 && plan.timing.signal == AmdDisplaySignal::Hdmi);

  // Refusals.
  CrtcMode m = mode_1080p();
  m.interlaced = true;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m, AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kBadMode);
  CHECK(plan.pitch == 0);   // cleared on a failure
  m = mode_1080p();
  m.h_sync_end = 2300;      // past the total
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m, AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kBadMode);
  m = mode_1080p();
  m.v_sync_start = 1079;    // inside the active area
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m, AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kBadMode);
  m = mode_1080p();
  m.h_display = 4100;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m, AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kBadMode);
  ScanoutClocks low = clocks;
  low.dispclk_khz = 140000;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), mode_1080p(), AmdDisplaySignal::DisplayPort, low, &plan) == ScanoutStatus::kBadClocks);
  low = clocks;
  low.refclk_khz = 0;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), mode_1080p(), AmdDisplaySignal::DisplayPort, low, &plan) == ScanoutStatus::kBadClocks);
  // 640x480 (25.175 MHz) on a 100 MHz reference is a ratio of 3.97; at 25 MHz it would be 4.0.
  ScanoutClocks vga = clocks;
  vga.pixel_khz = 25175;
  vga.dispclk_khz = vga.dppclk_khz = 30000;
  const CrtcMode m480{25175, 640, 656, 752, 800, 480, 490, 492, 525, true, true, false, false, false};
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m480, AmdDisplaySignal::Dvi, vga, &plan) == ScanoutStatus::kOk);
  vga.pixel_khz = 25000;
  CrtcMode m25 = m480;
  m25.pixel_clock_khz = 25000;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m25, AmdDisplaySignal::Dvi, vga, &plan) == ScanoutStatus::kClockRatio);
  // A blank of one line, then of three lines (VSTARTUP 2 leaves one prefetch line), then of four (two prefetch lines: enough).
  m = mode_1080p();
  m.v_total = 1081;
  m.v_sync_start = 1080;
  m.v_sync_end = 1081;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m, AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kNoPrefetchTime);
  m = mode_1080p();
  m.v_total = 1083;
  m.v_sync_start = 1081;
  m.v_sync_end = 1082;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m, AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kNoPrefetchTime);
  m.v_total = 1084;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), m, AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kOk &&
        plan.dlg.dst_y_prefetch == 8);
  // A blank end past 13 bits of reference cycles (a 4000-pixel line at 3.96 reference cycles per pixel).
  const CrtcMode wide{25000, 640, 656, 752, 4000, 480, 490, 492, 525, false, false, false, false, false};
  ScanoutClocks near4 = vga;
  near4.refclk_khz = 99000;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, box_navi10(), wide, AmdDisplaySignal::Dvi, near4, &plan) == ScanoutStatus::kField);
  CHECK(scanout_status_name(ScanoutStatus::kField)[0] != 'u' && scanout_status_name(ScanoutStatus::kOk)[0] == 'o');
  // An empty bounding box (no chunk sizes) is refused, not read as chunk code -10.
  DisplayBoundingBox empty;
  CHECK(scanout_plan(AmdDisplayVersion::Dcn20, empty, mode_1080p(), AmdDisplaySignal::DisplayPort, clocks, &plan) == ScanoutStatus::kField);
}

void test_ddc_line() {
  const uint32_t hpd_a = 0x34C0 + kDcGpioHpdADword;
  amd_atom::AtomFwGpioPin pin;
  uint8_t line = 0xFF;
  pin.register_index = 0x34C0 + 0x28D1;
  CHECK(display_ddc_line_of_gpio(pin, hpd_a, &line) && line == 0);
  pin.register_index = 0x34C0 + 0x28D1 + 5 * 4;
  CHECK(display_ddc_line_of_gpio(pin, hpd_a, &line) && line == 5);
  pin.register_index = 0x34C0 + 0x28D1 + 6 * 4;   // a seventh line: DDCVGA's neighbourhood, not on DCN 2.0
  CHECK(!display_ddc_line_of_gpio(pin, hpd_a, &line));
  pin.register_index = 0x34C0 + 0x28D0;           // the MASK register, not _A
  CHECK(!display_ddc_line_of_gpio(pin, hpd_a, &line));
  pin.register_index = 0x34C0 + 0x28D1 + 2;
  CHECK(!display_ddc_line_of_gpio(pin, hpd_a, &line));
  pin.register_index = 0x10;                       // below the segment
  CHECK(!display_ddc_line_of_gpio(pin, hpd_a, &line));
  CHECK(!display_ddc_line_of_gpio(pin, 0x100, &line));   // an HPD dword below its own offset
}

// ------------------------------------------------------------------------------------------------------------------- lighting

void test_dp() {
  Rig rig;
  CHECK(rig.ok);
  if (!rig.ok) return;
  rig.plug_dp();
  AmdNavi1xScreen screen(rig.allocator, rig.time, "AMD Navi 10");
  CHECK(!screen.attached() && screen.last_status() == ScreenStatus::kDetached && !screen.initialize());
  CHECK(screen.attach(rig.attachment) && screen.attached());
  CHECK(screen.connector_count() == 3);
  ConnectorInfo info;
  CHECK(screen.connector_info(0, &info) && info.connected && info.type == ConnectorType::DisplayPort && std::string(info.name) == "DP-1" &&
        info.preferred_width == 1920 && info.preferred_height == 1080);
  CHECK(screen.connector_info(1, &info) && !info.connected && info.type == ConnectorType::Hdmi && std::string(info.name) == "HDMI-1");
  CHECK(screen.connector_info(2, &info) && !info.connected && info.type == ConnectorType::Internal && std::string(info.name) == "eDP-1");
  CHECK(!screen.connector_info(3, &info) && !screen.connector_info(0, nullptr));
  uint8_t edid[256];
  CHECK(screen.read_edid(0, ByteView(edid, sizeof(edid))) == 128 && edid[54] == 0x02 && edid[1] == 0xFF);
  CHECK(screen.read_edid(0, ByteView(edid, 16)) == 16 && screen.read_edid(1, ByteView(edid, sizeof(edid))) == 0);
  CHECK(screen.mode_available(0, 1920, 1080) && !screen.mode_available(0, 1024, 768) && !screen.mode_available(1, 1920, 1080));
  MonitorMode modes[4];
  CHECK(screen.device_modes(0, modes, 4) == 1 && modes[0].width == 1920 && modes[0].refresh_millihz == 60000 && modes[0].preferred);
  CHECK(screen.device_modes(0, nullptr, 4) == 0 && screen.device_modes(9, modes, 4) == 0);

  // DisplayCore's DCN 2.0 register companions have no DP_CONFIG / DP_DPHY_INTERNAL_CTRL, so AmdDisplayLinkEncoder::configure_dp refuses
  // the DP SST link (MissingRegister) before training (status file: integration request R11). The light is undone and nothing counted.
  CHECK(!screen.initialize());
  CHECK(screen.last_status() == ScreenStatus::kStream && screen.last_stream_status() == S::MissingRegister && !screen.lit());
  CHECK(screen.last_plan_status() == ScanoutStatus::kOk && screen.width() == 0 && rig.smu.counts.empty());
  // The pixel clock went through the VBIOS DP DTO and the link was chosen as RBR x4 (5.18 Gb/s for the 3.56 Gb/s stream): PHYCLK 162 MHz.
  CHECK(!rig.vbios.pixel_clocks.empty() && rig.vbios.pixel_clocks.back().pll == amd_atom::fw::ATOM_DP_DTO &&
        rig.vbios.pixel_clocks.back().clock_100hz == 1485000 && rig.vbios.pixel_clocks.back().otg == 0);
  CHECK(rig.smu.minima.size() == 4 && rig.smu.minima[3].first == DisplaySmuClock::kPhyclk && rig.smu.minima[3].second == 162);
  CHECK(!rig.called("phy 0 enable") && rig.control.drives.empty());
  CHECK(rig.get(Fd::OtgControl_OtgMasterEn, 0) == 0);   // put out again
  uint64_t base = 0, bytes = 0;
  CHECK(!screen.framebuffer_range(&base, &bytes));
  screen.shutdown();
  CHECK(!screen.attached());
}

// The HDMI connector lit with a DVI sink: clocks, DENTIST, DLG/TTU, watermarks, the surface, present, detach and relight.
void test_lit() {
  Rig rig;
  CHECK(rig.ok);
  if (!rig.ok) return;
  rig.plug_hdmi();
  AmdNavi1xScreen screen(rig.allocator, rig.time, "AMD Navi 10");
  CHECK(screen.attach(rig.attachment));
  const size_t before = rig.mmio.write_count();
  CHECK(screen.initialize());
  if (!screen.lit()) {
    printf("  hdmi: %s plan %s stream %u\n", screen_status_name(screen.last_status()), scanout_status_name(screen.last_plan_status()),
           unsigned(screen.last_stream_status()));
  }
  CHECK(screen.lit() && screen.primary_connector() == 1 && screen.width() == 1920 && screen.height() == 1080 && screen.current_mode() == 0);
  CHECK(screen.last_status() == ScreenStatus::kOk && screen.mode_count() == 1);
  DisplayMode dm;
  CHECK(screen.mode_info(0, &dm) && dm.width == 1920 && dm.height == 1080 && !screen.mode_info(1, &dm));
  // Clocks: DISPCLK = the lowest DENTIST clock at or above 115 % of 148.5 MHz (170.8 MHz).
  const uint32_t did = amd_display_dentist_did(3600000, 170775);
  CHECK(rig.get(Fd::DentistDispclkCntl_DentistDispclkWdivider) == did && rig.get(Fd::DentistDispclkCntl_DentistDppclkWdivider) == did);
  const uint32_t dispclk = amd_display_dentist_clock_khz(3600000, did);
  CHECK(dispclk >= 170775 && dispclk < 180000);
  // The SMU's minima (DCEFCLK at the top state, DISPCLK, PIXCLK, PHYCLK at the TMDS clock), then NumOfDisplays 1.
  CHECK(rig.smu.minima.size() == 4);
  if (rig.smu.minima.size() == 4) {
    CHECK(rig.smu.minima[0].first == DisplaySmuClock::kDcefclk && rig.smu.minima[0].second >= 506);
    CHECK(rig.smu.minima[1].first == DisplaySmuClock::kDispclk && rig.smu.minima[1].second == (dispclk + 999) / 1000);
    CHECK(rig.smu.minima[2].first == DisplaySmuClock::kPixclk && rig.smu.minima[2].second == 149);
    CHECK(rig.smu.minima[3].first == DisplaySmuClock::kPhyclk && rig.smu.minima[3].second == 149);
  }
  CHECK(rig.smu.counts.size() == 1 && rig.smu.counts[0] == 1);
  // DLG/TTU of pipe 0 and every watermark set at its maximum.
  uint32_t v = 0;
  CHECK(rig.engine->registers().read_field(Fd::DlgRefFreqToPixFreq_RefFreqToPixFreq, 0, &v) && v == uint32_t((uint64_t{27000} << 19) / 148500));
  CHECK(rig.engine->registers().read_field(Fd::DlgPrefetchSettings_VratioPrefetch, 0, &v) && v == (1u << 19));
  const uint32_t urgent_max = (1u << rig.engine->registers().field(Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL).bits) - 1;
  for (uint32_t set = 0; set < 4; ++set) CHECK(rig.get(Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL, set) == urgent_max);
  // The VBIOS: the PHY D PLL as a DVI clock, the transmitter enabled; the EDID read over DDC id 0x93.
  CHECK(!rig.vbios.pixel_clocks.empty() && rig.vbios.pixel_clocks.back().pll == amd_atom::fw::ATOM_COMBOPHY_PLL0 + 3 &&
        rig.vbios.pixel_clocks.back().mode == AmdVbiosEncoderMode::Dvi && !rig.vbios.pixel_clocks.back().dvi_dual_link &&
        rig.vbios.pixel_clocks.back().clock_100hz == 1485000);
  CHECK(rig.called("phy 3 enable") && rig.control.last_ddc == 0x93 && rig.control.drives.empty());
  CHECK(rig.get(Fd::OtgControl_OtgMasterEn, 0) == 1 && rig.get(Fd::OtgHTotal_OtgHTotal, 0) == 2199);
  CHECK(rig.mmio.write_count() > before);
  // Drawing goes to the shadow copy; present() copies the dirty rectangle into the surface.
  screen.fill_rect(10, 20, 4, 2, 0x00112233);
  const uint8_t* px = &rig.surface[(20 * 1920 + 10) * 4];
  CHECK(px[0] == 0);   // the black of the first present, not yet the new colour
  screen.present();
  CHECK(px[0] == 0x33 && px[1] == 0x22 && px[2] == 0x11);
  CHECK(rig.surface[(22 * 1920 + 10) * 4] == 0 && rig.surface[(20 * 1920 + 14) * 4] == 0);
  uint64_t base = 0, bytes = 0;
  CHECK(screen.framebuffer_range(&base, &bytes) && base == 0xE0400000ull && bytes == kScanoutSurfaceBytes);
  uint64_t total = 0, used = 0;
  CHECK(screen.video_memory(&total, &used) && total == (8ull << 30) && used == 1920ull * 4 * 1080);
  PciAddress pci;
  CHECK(screen.pci_location(&pci) && pci.bus == 3);
  CHECK(screen.monitor_source() == &screen);
  CHECK(screen.set_display_mode(1, 1920, 1080) && !screen.set_display_mode(1, 800, 600) && !screen.set_display_mode(0, 1920, 1080));
  CHECK(screen.set_mode(0) && !screen.set_mode(1));

  // Detach (suspend): the output put out, NumOfDisplays 0; drawing still lands in the shadow copy; attach lights it again and shows it.
  screen.detach();
  CHECK(!screen.lit() && !screen.attached() && screen.last_status() == ScreenStatus::kDetached && rig.smu.counts.size() == 2 &&
        rig.smu.counts[1] == 0);
  CHECK(!screen.framebuffer_range(&base, &bytes) && screen.mode_count() == 1);
  screen.detach();   // twice: nothing more happens
  CHECK(rig.smu.counts.size() == 2);
  screen.fill_rect(0, 0, 1, 1, 0x00445566);
  CHECK(screen.attach(rig.attachment) && screen.lit() && screen.primary_connector() == 1 && rig.smu.counts.size() == 3 && rig.smu.counts[2] == 1);
  CHECK(px[0] == 0x33 && rig.surface[0] == 0x66);
  screen.shutdown();
  CHECK(!screen.lit() && !screen.attached());
}

void test_hdmi_dvi_and_fallback() {
  {
    // An HDMI connector with a DVI sink (no CTA HDMI block): TMDS through the PHY D PLL, the EDID over DDC id 0x93.
    Rig rig;
    CHECK(rig.ok);
    if (!rig.ok) return;
    rig.plug_hdmi();
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment) && screen.initialize() && screen.primary_connector() == 1);
    CHECK(rig.control.last_ddc == 0x93);
    CHECK(!rig.vbios.pixel_clocks.empty() && rig.vbios.pixel_clocks.back().pll == amd_atom::fw::ATOM_COMBOPHY_PLL0 + 3 &&
          rig.vbios.pixel_clocks.back().mode == AmdVbiosEncoderMode::Dvi && !rig.vbios.pixel_clocks.back().dvi_dual_link);
    CHECK(rig.control.drives.empty() && rig.smu.minima.size() == 4 && rig.smu.minima[3].second == 149);
    ConnectorInfo info;
    CHECK(screen.connector_info(1, &info) && info.connected && std::string(info.name) == "HDMI-1");
  }
  {
    // A sink without an EDID (nobody answers on the DDC line): the DMT modes, largest first.
    Rig rig;
    if (!rig.ok) return;
    rig.plug_hdmi(false);
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment));
    MonitorMode modes[8];
    CHECK(screen.device_modes(1, modes, 8) == 3 && modes[0].width == 1024 && modes[1].width == 800 && modes[2].width == 640 && !modes[0].preferred);
    CHECK(screen.initialize() && screen.width() == 1024 && screen.height() == 768);
    ConnectorInfo info;
    CHECK(screen.connector_info(1, &info) && info.preferred_width == 0);
    CHECK(screen.set_mode(2) && screen.width() == 640 && screen.current_mode() == 2);
    uint64_t total = 0, used = 0;
    CHECK(screen.set_display_mode(1, 800, 600) && screen.width() == 800 && screen.video_memory(&total, &used) && used == 832ull * 4 * 600);
  }
  {
    // A corrupt EDID (one bit flipped: the checksum fails every try) is no EDID; a truncated answer (the DDC line fails) the same.
    Rig rig;
    if (!rig.ok) return;
    rig.plug_hdmi();
    rig.control.edid[60] ^= 0x04;
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment));
    uint8_t edid[128];
    CHECK(screen.read_edid(1, ByteView(edid, sizeof(edid))) == 0 && screen.mode_available(1, 1024, 768) && !screen.mode_available(1, 1920, 1080));
    rig.control.edid = edid_1080p();
    rig.control.fail = true;
    CHECK(!screen.refresh_connectors() && screen.read_edid(1, ByteView(edid, sizeof(edid))) == 0);
    rig.control.fail = false;
    CHECK(screen.refresh_connectors() && screen.mode_available(1, 1920, 1080));
  }
}

void test_hotplug() {
  Rig rig;
  if (!rig.ok) return;
  AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
  CHECK(screen.attach(rig.attachment));
  CHECK(!screen.initialize() && screen.last_status() == ScreenStatus::kNoDisplay && !screen.lit());
  CHECK(screen.width() == 0 && screen.mode_count() == 0);
  CHECK(!screen.refresh_connectors());   // nothing changed
  rig.plug_hdmi();
  screen.note_hotplug();
  CHECK(screen.hotplug_pending());
  CHECK(screen.refresh_connectors() && !screen.hotplug_pending());
  CHECK(screen.initialize() && screen.primary_connector() == 1);
  // Pulled out while lit: the output goes dark.
  rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 0, 3);
  CHECK(screen.refresh_connectors() && !screen.lit() && screen.primary_connector() == kMaxDisplayLinks);
  CHECK(rig.smu.counts.size() == 2 && (!rig.smu.counts.empty() && rig.smu.counts.back() == 0));
}

void test_failures() {
  {
    // A bad attachment, a stopped engine, a small or misaligned surface.
    Rig rig;
    if (!rig.ok) return;
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    ScreenAttachment a = rig.attachment;
    a.engine = nullptr;
    CHECK(!screen.attach(a) && screen.last_status() == ScreenStatus::kDetached);
    a = rig.attachment;
    a.links_control = nullptr;
    CHECK(!screen.attach(a));
    a = rig.attachment;
    a.memory.surface = a.memory.surface.first(1024);
    CHECK(!screen.attach(a));
    a = rig.attachment;
    a.memory.surface_mc += 0x40;
    CHECK(!screen.attach(a));
    a = rig.attachment;
    a.dentist_vco_khz = 0;
    CHECK(!screen.attach(a) && !screen.attached());
    // The DCHUB reference: a 10 MHz crystal is below 20 MHz.
    a = rig.attachment;
    a.dccg_reference_khz = 10000;
    CHECK(!screen.attach(a) && screen.last_status() == ScreenStatus::kReference);
    // Out of memory for the DisplayCore objects.
    rig.allocator.count = 0;
    rig.allocator.fail_at = 0;
    CHECK(!screen.attach(rig.attachment) && screen.last_status() == ScreenStatus::kOutOfMemory && !screen.attached());
    rig.allocator.fail_at = -1;
    rig.engine->stop();
    CHECK(!screen.attach(rig.attachment) && screen.last_status() == ScreenStatus::kDetached);
  }
  {
    // The VBIOS refuses the pixel clock: the stream's own failure.
    Rig rig;
    if (!rig.ok) return;
    rig.plug_dp();
    rig.vbios.fail_on = "pclk";
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment) && !screen.initialize());
    CHECK(screen.last_status() == ScreenStatus::kStream && screen.last_stream_status() != S::Ok);
  }
  {
    // The SMU refuses a minimum (NotSupported is accepted: the clock is fixed); NumOfDisplays refused leaves no count to take back.
    Rig rig;
    if (!rig.ok) return;
    rig.plug_hdmi();
    rig.smu.hard_min_status = SmuStatus::Failed;
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment) && !screen.initialize() && screen.last_status() == ScreenStatus::kClocks);
    rig.smu.hard_min_status = SmuStatus::NotSupported;
    rig.smu.count_status = SmuStatus::NotSupported;
    CHECK(screen.initialize() && screen.lit());
    screen.detach();
    CHECK(rig.smu.counts.size() == 1);   // only the refused NumOfDisplays 1
  }
  {
    // DENTIST never reports the change: the DISPCLK step times out.
    Rig rig;
    if (!rig.ok) return;
    rig.plug_hdmi();
    rig.set(Fd::DentistDispclkCntl_DentistDispclkChgDone, 0);
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment) && !screen.initialize() && screen.last_status() == ScreenStatus::kClocks);
  }
  {
    // No SMU: the clocks are DENTIST's alone, no NumOfDisplays.
    Rig rig;
    if (!rig.ok) return;
    rig.plug_hdmi();
    rig.attachment.smu = nullptr;
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment) && screen.initialize() && rig.smu.minima.empty() && rig.smu.counts.empty());
  }
  {
    // An eDP panel with its HPD up: sensed, but not lit (panel power sequencing is not driven).
    Rig rig;
    if (!rig.ok) return;
    rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 4);
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment) && !screen.initialize() && screen.last_status() == ScreenStatus::kNoDisplay);
    ConnectorInfo info;
    CHECK(screen.connector_info(2, &info) && info.connected);
    MonitorMode modes[2];
    CHECK(screen.device_modes(2, modes, 2) == 0);
  }
  {
    // A DP sink whose AUX does not answer the DPCD: connected, no modes.
    Rig rig;
    if (!rig.ok) return;
    rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 0);
    rig.aux->forced.push_back({FakeAmdDisplayAux::Force::Timeout});
    for (int i = 0; i < 64; ++i) rig.aux->forced.push_back({FakeAmdDisplayAux::Force::Timeout});
    AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
    CHECK(screen.attach(rig.attachment));
    ConnectorInfo info;
    CHECK(screen.connector_info(0, &info) && info.connected && !screen.mode_available(0, 1024, 768));
  }
  CHECK(screen_status_name(ScreenStatus::kTraining)[0] == 'D' && screen_status_name(ScreenStatus::kOk)[0] == 'o');
}

void test_threads() {
  Rig rig;
  if (!rig.ok) return;
  rig.plug_hdmi(false);
  AmdNavi1xScreen screen(rig.allocator, rig.time, "screen");
  CHECK(screen.attach(rig.attachment) && screen.initialize());
  std::atomic<bool> stop{false};
  std::thread drawer([&] {
    uint32_t colour = 0;
    while (!stop.load()) {
      screen.fill_rect(0, 0, 16, 16, colour++);
      screen.present();
      screen.note_hotplug();
    }
  });
  std::thread prober([&] {
    for (int i = 0; i < 20; ++i) {
      (void)screen.refresh_connectors();
      ConnectorInfo info;
      (void)screen.connector_info(1, &info);
      uint64_t total = 0, used = 0;
      (void)screen.video_memory(&total, &used);
    }
  });
  for (int i = 0; i < 6; ++i) CHECK(screen.set_mode(static_cast<uint32_t>(i % 3)));
  prober.join();
  stop.store(true);
  drawer.join();
  CHECK(screen.lit());
  screen.detach();
  CHECK(!screen.lit());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_plan();
  test_ddc_line();
  test_dp();
  test_lit();
  test_hdmi_dvi_and_fallback();
  test_hotplug();
  test_failures();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi1xScreenTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xScreenTest: all passed\n");
  return 0;
}
