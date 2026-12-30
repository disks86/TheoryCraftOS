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

// Host test of AmdNavi1xDisplayEngine (Navi1x.md 12 through DisplayCore.md 7.2): the identity and segment bases from the layout (DCN 2.0,
// 2.0.3, none, another version), the IH sources of client 0x04, and the whole start on a register model of the DCN 2.0 registers with a
// recording VBIOS and a fake SMU: DISPCLK from the DENTIST divider and the VCO, the bounding box from the SMU's clocks, the watermark
// table sent to it, the golden init and link-encoder INIT calls, the HPD pins enabled and armed, the interrupt decode and acknowledgement,
// the vblank enable, stop(); and each failing step (setup, HPD, SMU clocks, VBIOS, watermarks), no SMU, Cyan Skillfish and the Navi 12
// DMCU without its firmware.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "FakeAmdDisplayVbios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSmuTables.hpp"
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

IpLayout layout(uint8_t major, uint8_t minor, uint8_t revision) {
  IpLayout l;
  BlockLayout& dcn = l[Block::kDcn];
  dcn.present = true;
  dcn.version.major = major;
  dcn.version.minor = minor;
  dcn.version.revision = revision;
  dcn.base_count = 4;
  dcn.base[0] = 0x0012;
  dcn.base[1] = 0x00C0;
  dcn.base[2] = 0x34C0;
  dcn.base[3] = 0x9000;
  return l;
}

class FakeSmu final : public IAmdNavi1xDisplaySmu {
 public:
  SmuStatus clocks_status = SmuStatus::Ok, watermarks_status = SmuStatus::Ok;
  DisplaySmuClocks answer;
  std::vector<uint8_t> watermarks;
  uint32_t clock_calls = 0;
  FakeSmu() {
    answer.memory_levels = 4;
    answer.memory_level_khz[0] = 100000;
    answer.memory_level_khz[1] = 500000;
    answer.memory_level_khz[2] = 875000;
    answer.memory_level_khz[3] = 1000000;
    answer.have_maxima = true;
    answer.max_dcfclk_khz = 1200000;
    answer.max_socclk_khz = 1200000;
    answer.max_dispclk_khz = 1284000;
    answer.max_phyclk_khz = 810000;
    answer.max_memclk_khz = 1000000;
  }
  SmuStatus display_clocks(DisplaySmuClocks* out) override {
    ++clock_calls;
    *out = clocks_status == SmuStatus::Ok ? answer : DisplaySmuClocks{};
    return clocks_status;
  }
  SmuStatus write_watermarks(ConstByteView table) override {
    if (watermarks_status == SmuStatus::Ok) watermarks.assign(table.data(), table.data() + table.size());
    return watermarks_status;
  }
  SmuStatus display_hard_min(DisplaySmuClock, uint32_t) override { return SmuStatus::NotSupported; }   // not used by the engine
  SmuStatus display_count(uint32_t) override { return SmuStatus::NotSupported; }
};

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  FakeAmdDisplayVbios vbios;
  FakeSmu smu;
  DisplayIdentity identity;
  std::unique_ptr<AmdNavi1xDisplayEngine> engine;
  std::map<uint64_t, std::vector<std::pair<Fd, Fd>>> mirrors;
  DisplayLinks links;
  DisplayEngineSetup setup;
  bool ok = false;

  explicit Rig(Chip chip = Chip::kNavi10, uint16_t pci = 0x731F, uint8_t minor_rev = 0) {
    ok = display_identity(chip_info(chip), layout(2, 0, minor_rev), pci, external_revision(chip_info(chip), 0), &identity) == S::Ok;
    if (!ok) return;
    engine = std::make_unique<AmdNavi1xDisplayEngine>(mmio, time, identity, vbios);
    AmdDisplayRegisterMap& map = engine->registers();
    for (uint32_t i = 0; i < 6; ++i) {
      mirror(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, Fd::OtgMasterUpdateLock_UpdateLockStatus, i);
      mirror(Fd::OtgBlankControl_OtgBlankDataEn, Fd::OtgBlankControl_OtgCurrentBlankState, i);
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
    if (has(Fd::DentistDispclkCntl_DentistDispclkWdivider)) set(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0x10);
    // Two links: DP on PHY A with HPD 1, HDMI on PHY D with HPD 4; a sink on HPD 4.
    links.count = 2;
    links.links[0].transmitter.transmitter = links.links[0].transmitter.dig = 0;
    links.links[0].transmitter.hpd = 0;
    links.links[0].has_hpd = true;
    links.links[0].connector = amd_atom::AtomConnectorType::DisplayPort;
    links.links[1].transmitter.transmitter = links.links[1].transmitter.dig = 3;
    links.links[1].transmitter.hpd = 3;
    links.links[1].transmitter.mode = AmdVbiosEncoderMode::Hdmi;
    links.links[1].has_hpd = true;
    links.links[1].connector = amd_atom::AtomConnectorType::HdmiA;
    if (has(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 3)) set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 3);
    setup.chip = &chip_info(chip);
    setup.crystal_khz = 27000;
    setup.dentist_vco_khz = 3600000;
    setup.links = &links;
    setup.smu = &smu;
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
};

void test_identity() {
  DisplayIdentity id;
  CHECK(display_identity(chip_info(Chip::kNavi10), layout(2, 0, 0), 0x731F, 1, &id) == S::Ok && id.identity.version == AmdDisplayVersion::Dcn20);
  CHECK(id.segments.base[0] == 0x12 && id.segments.base[2] == 0x34C0 && id.segments.base[3] == 0x9000 && id.segments.known[3]);
  CHECK(display_identity(chip_info(Chip::kNavi14), layout(2, 0, 2), 0x7340, 0x15, &id) == S::Ok && id.identity.version == AmdDisplayVersion::Dcn20);
  CHECK(display_identity(chip_info(Chip::kCyanSkillfish), layout(2, 0, 3), 0x13FE, 0x82, &id) == S::Ok &&
        id.identity.version == AmdDisplayVersion::Dcn201);
  CHECK(display_identity(chip_info(Chip::kNavi10), layout(3, 0, 0), 0x731F, 1, &id) == S::NotSupported && id.identity.version == AmdDisplayVersion::Unknown);
  CHECK(display_identity(chip_info(Chip::kNavi10), layout(2, 1, 0), 0x731F, 1, &id) == S::NotSupported);
  IpLayout none;
  CHECK(display_identity(chip_info(Chip::kCyanSkillfish), none, 0x13FE, 0x82, &id) == S::NotSupported);
  // The fixed layout of Cyan Skillfish has no display block.
  fixed_layout(chip_info(Chip::kCyanSkillfish), &none);
  CHECK(display_identity(chip_info(Chip::kCyanSkillfish), none, 0x13FE, 0x82, &id) == S::NotSupported);

  const DisplayIrqSources sources = display_irq_sources(AmdDisplayVersion::Dcn20, 6);
  CHECK(sources.count >= 7 && sources.view().size() == sources.count);
  bool hpd = false;
  for (uint32_t i = 0; i < sources.count; ++i) {
    hpd |= sources.source[i] == 0x09;
    if (i > 0) CHECK(sources.source[i] > sources.source[i - 1]);
  }
  CHECK(hpd);
  for (uint32_t otg = 0; otg < 6; ++otg) {
    const Optional<AmdDisplayIrqRoute> route = amd_display_irq_route(AmdDisplayVersion::Dcn20, AmdDisplayIrqKind::VUpdateNoLock, otg);
    CHECK(route.has_value());
    bool found = false;
    for (uint32_t i = 0; route && i < sources.count; ++i) found |= sources.source[i] == route->src_id;
    CHECK(found);
  }
  CHECK(display_irq_sources(AmdDisplayVersion::Dcn20, 2).count < sources.count);
  CHECK(display_irq_sources(AmdDisplayVersion::Unknown, 6).count == 0);
}

void test_start() {
  Rig rig;
  CHECK(rig.ok);
  if (!rig.ok) return;
  AmdNavi1xDisplayEngine& e = *rig.engine;
  CHECK(e.resources().otgs == 6 && e.resources().hpds >= 4);
  // Nothing answers before start().
  CHECK(!e.handle_interrupt(kDisplayIhClient, 0x09, 0).has_value() && e.set_vblank(0, true) == S::BadArgument);
  DisplayEngineReport report;
  const S status = e.start(rig.setup, &report);
  CHECK(status == S::Ok && report.failed == DisplayStep::kNone && e.running());
  if (status != S::Ok) printf("  start: step %s status %u\n", display_step_name(report.failed), unsigned(status));
  // Step 1: DID 0x10 is a divider of 4: 900 MHz at 3.6 GHz; the SMU's four levels rebuilt the states.
  CHECK(report.dispclk_did == 0x10 && report.dispclk_khz == 900000 && report.smu_clocks && rig.smu.clock_calls == 1);
  CHECK(report.box_source == DisplayClockSource::kRebuilt && e.bounding_box().has_value());
  // Step 14: four reader sets in the DCEFCLK rows.
  CHECK(report.watermark_readers == 4 && rig.smu.watermarks.size() == smu::watermarks::kBytes);
  if (rig.smu.watermarks.size() == smu::watermarks::kBytes) {
    const uint32_t row3 = (smu::wm_clock::kDcefclk * smu::kNumWmRanges + 3) * smu::watermark_row::kBytes;
    CHECK(rig.smu.watermarks[row3 + smu::watermark_row::kWmSetting.offset] == 3);
    CHECK(rig.smu.watermarks[row3 + smu::watermark_row::kMinUclk.offset] == 0x6C);   // 876 MHz
  }
  // Steps 3 and 5 through the VBIOS: golden init, then INIT of PHY A and PHY D.
  CHECK(rig.vbios.index_of("gate 1 init") == 0 && rig.vbios.index_of("phy 0 init") != SIZE_MAX && rig.vbios.index_of("phy 3 init") != SIZE_MAX);
  CHECK(rig.vbios.index_of("phy 0 init") > rig.vbios.index_of("gate 6 disable"));
  // The DCCG reference: 27 MHz from the crystal.
  CHECK(report.bring_up.init.dchub_reference_khz == 27000);
  // HPD 1 and 4 enabled and armed, the others not; Navi 10 has no DMCU in use.
  CHECK(report.hpd_pins == 0x9 && !report.dmcu_running && !report.dmcu_unloaded);
  CHECK(rig.get(Fd::DcHpdControl_DcHpdEn, 0) == 1 && rig.get(Fd::DcHpdControl_DcHpdEn, 3) == 1 && rig.get(Fd::DcHpdControl_DcHpdEn, 1) == 0);
  CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 0) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 3) == 1 &&
        rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 2) == 0);
  // A second start while running is refused.
  DisplayEngineReport again;
  CHECK(e.start(rig.setup, &again) == S::BadArgument && again.failed == DisplayStep::kSetup && e.running());

  // Interrupts: HPD 4 (the sink is there), the HPD RX line, VUPDATE_NO_LOCK of OTG 2; another client or an unknown source: nothing.
  Optional<AmdNavi1xDisplayEngine::Event> ev = e.handle_interrupt(kDisplayIhClient, 0x09, 3);
  CHECK(ev.has_value() && ev->irq.kind == AmdDisplayIrqKind::Hpd && ev->irq.instance == 3 && ev->connected);
  CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntPolarity, 3) == 0);   // re-armed for the disconnect
  ev = e.handle_interrupt(kDisplayIhClient, 0x09, 6);
  CHECK(ev.has_value() && ev->irq.kind == AmdDisplayIrqKind::HpdRx && ev->irq.instance == 0);
  const Optional<AmdDisplayIrqRoute> vu = amd_display_irq_route(AmdDisplayVersion::Dcn20, AmdDisplayIrqKind::VUpdateNoLock, 2);
  CHECK(vu.has_value());
  if (vu) {
    ev = e.handle_interrupt(kDisplayIhClient, vu->src_id, vu->ctx_id == kAmdDisplayIrqAnyContext ? 0 : vu->ctx_id);
    CHECK(ev.has_value() && ev->irq.kind == AmdDisplayIrqKind::VUpdateNoLock && ev->irq.instance == 2);
  }
  CHECK(!e.handle_interrupt(0x05, 0x09, 0).has_value() && !e.handle_interrupt(kDisplayIhClient, 0xF0, 0).has_value());
  // Vblank on OTG 2; OTG 6 does not exist.
  const size_t writes = rig.mmio.writes().size();
  CHECK(e.set_vblank(2, true) == S::Ok && rig.mmio.writes().size() > writes);
  CHECK(e.set_vblank(6, true) == S::BadArgument);
  // stop(): the HPD pins off, nothing decoded any more.
  e.stop();
  CHECK(!e.running() && rig.get(Fd::DcHpdControl_DcHpdEn, 0) == 0 && rig.get(Fd::DcHpdControl_DcHpdEn, 3) == 0 &&
        rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 3) == 0);
  CHECK(!e.handle_interrupt(kDisplayIhClient, 0x09, 3).has_value());
}

void test_failures() {
  {
    Rig rig;
    DisplayEngineReport report;
    rig.setup.links = nullptr;
    CHECK(rig.engine->start(rig.setup, &report) == S::BadArgument && report.failed == DisplayStep::kSetup && rig.vbios.calls.empty());
    rig.setup.links = &rig.links;
    rig.setup.crystal_khz = 0;
    CHECK(rig.engine->start(rig.setup, &report) == S::BadArgument && report.failed == DisplayStep::kSetup);
    rig.setup.crystal_khz = 27000;
    rig.setup.dentist_vco_khz = 0;
    CHECK(rig.engine->start(rig.setup, &report) == S::BadArgument);
    rig.setup.dentist_vco_khz = 3600000;
    rig.links.count = kMaxDisplayLinks + 1;
    CHECK(rig.engine->start(rig.setup, &report) == S::BadArgument);
    rig.links.count = 2;
    rig.links.links[1].transmitter.hpd = 6;   // no such pin
    CHECK(rig.engine->start(rig.setup, &report) == S::BadArgument && report.failed == DisplayStep::kHpd && !rig.engine->running());
  }
  {
    Rig rig;
    rig.smu.clocks_status = SmuStatus::Timeout;
    DisplayEngineReport report;
    CHECK(rig.engine->start(rig.setup, &report) == S::Failed && report.failed == DisplayStep::kSmuClocks && report.smu_status == SmuStatus::Timeout);
    CHECK(!rig.engine->running() && rig.vbios.calls.empty() && rig.get(Fd::DcHpdControl_DcHpdEn, 0) == 0);   // stopped again
  }
  {
    Rig rig;
    rig.vbios.fail_on = "gate 1 init";
    DisplayEngineReport report;
    CHECK(rig.engine->start(rig.setup, &report) == S::Failed && report.failed == DisplayStep::kBringUp && rig.smu.watermarks.empty());
    CHECK(!rig.engine->running());
  }
  {
    Rig rig;
    rig.smu.watermarks_status = SmuStatus::Failed;
    DisplayEngineReport report;
    CHECK(rig.engine->start(rig.setup, &report) == S::Failed && report.failed == DisplayStep::kWatermarks && report.smu_status == SmuStatus::Failed);
    CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 0) == 0);   // step 15 did not run
  }
  {
    // A DENTIST divider outside 0x08..0x7F: no clock, but the start goes on (the clock is a report).
    Rig rig;
    rig.set(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0x02);
    DisplayEngineReport report;
    CHECK(rig.engine->start(rig.setup, &report) == S::Ok && report.dispclk_khz == 0);
  }
  {
    // Too many memory levels from the SMU: no bounding box.
    Rig rig;
    rig.smu.answer.memory_levels = kDisplayMaxMemoryLevels + 1;
    DisplayEngineReport report;
    CHECK(rig.engine->start(rig.setup, &report) == S::Failed && report.failed == DisplayStep::kBoundingBox);
  }
}

void test_variants() {
  {
    // No SMU: the default states, no watermark table, the rest runs.
    Rig rig;
    rig.setup.smu = nullptr;
    DisplayEngineReport report;
    CHECK(rig.engine->start(rig.setup, &report) == S::Ok && !report.smu_clocks && report.box_source == DisplayClockSource::kDefaults &&
          report.watermark_readers == 0);
  }
  {
    // Navi 12: the DMCU is the part's, its firmware not loaded (DC_DMCU_SCRATCH 0): left out, the start goes on.
    Rig rig(Chip::kNavi12, 0x7360);
    CHECK(rig.ok);
    if (rig.ok) {
      DisplayEngineReport report;
      const S status = rig.engine->start(rig.setup, &report);
      CHECK(status == S::Ok && report.dmcu_unloaded && !report.dmcu_running);
      if (status != S::Ok) printf("  navi12 start: step %s status %u\n", display_step_name(report.failed), unsigned(status));
    }
  }
  {
    // Cyan Skillfish (DCN 2.0.3): two OTGs and HPD lines, no bounding box (no constants). DisplayCore's DCN 2.0.1 register table has no
    // DOMAIN_PG_CONFIG force-on field, so its step 7 stops the bring-up (status file: open gap, DisplayCore integration request).
    Rig rig(Chip::kCyanSkillfish, 0x13FE, 3);
    CHECK(rig.ok);
    if (rig.ok) {
      CHECK(rig.engine->resources().otgs == 2);
      rig.links.count = 1;
      DisplayEngineReport report;
      const S status = rig.engine->start(rig.setup, &report);
      CHECK(status == S::MissingRegister && report.failed == DisplayStep::kBringUp && !rig.engine->bounding_box().has_value() &&
            report.box_source == DisplayClockSource::kDefaults && rig.smu.watermarks.empty() && !rig.engine->running());
      CHECK(rig.engine->set_vblank(0, true) == S::BadArgument);
    }
  }
  CHECK(display_step_name(DisplayStep::kWatermarks)[0] != '?' && display_start_step_name(DisplayStartStep::kLinks)[0] != '?');
}

// The interrupt thread half decoding and acknowledging HPD and VUPDATE entries, and a client turning vblank on and off, while the device's
// stop path stops the engine (AmdNavi1xDevice::stop_engines runs before the IH ring is off): no race, and after stop() nothing is
// acknowledged and every interrupt is disabled. Run under TSan as well as ASan/UBSan.
void test_threads() {
  for (int round = 0; round < 4; ++round) {
    Rig rig;
    CHECK(rig.ok);
    if (!rig.ok) return;
    DisplayEngineReport report;
    CHECK(rig.engine->start(rig.setup, &report) == S::Ok);
    AmdNavi1xDisplayEngine& e = *rig.engine;
    const Optional<AmdDisplayIrqRoute> vu = amd_display_irq_route(AmdDisplayVersion::Dcn20, AmdDisplayIrqKind::VUpdateNoLock, 1);
    CHECK(vu.has_value());
    if (!vu) return;
    std::atomic<bool> go{false};
    std::atomic<uint32_t> handled{0};
    std::thread ih([&] {
      while (!go.load()) {}
      for (int i = 0; i < 400; ++i) {
        handled += e.handle_interrupt(kDisplayIhClient, 0x09, 3).has_value();
        handled += e.handle_interrupt(kDisplayIhClient, vu->src_id, vu->ctx_id == kAmdDisplayIrqAnyContext ? 0 : vu->ctx_id).has_value();
      }
    });
    std::thread client([&] {
      while (!go.load()) {}
      for (int i = 0; i < 200; ++i) (void)e.set_vblank(1, (i & 1) == 0);
    });
    go.store(true);
    for (int i = 0; i < round * 50; ++i) std::this_thread::yield();
    e.stop();
    ih.join();
    client.join();
    CHECK(!e.running() && !e.handle_interrupt(kDisplayIhClient, 0x09, 3).has_value() && e.set_vblank(1, true) == S::BadArgument);
    CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 3) == 0 && rig.get(Fd::DcHpdControl_DcHpdEn, 3) == 0);
    CHECK(handled.load() <= 800);
  }
}

}  // namespace

int main() {
  test_identity();
  test_start();
  test_failures();
  test_variants();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi1xDisplayEngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xDisplayEngineTest: all passed\n");
  return 0;
}
