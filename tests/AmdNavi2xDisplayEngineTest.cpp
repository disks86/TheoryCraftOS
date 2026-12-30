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

// The display engine of the discrete GC 10.3 chips (AmdNavi2xDisplayEngine) against a DCN 3.0 register model with DisplayCore's DMCUB
// and SMU mailbox models and a recording VBIOS: the identity per chip, the IH sources, the watermark-range table, a whole start (the
// DMCUB windows and boot, the 7.2 steps with this unit's hooks, the SMU messages of step 14, the HPD pins with their debounce and
// interrupts), interrupt decoding and acknowledgement, vblank, stop, suspend and resume, every failure path (each leaves no interrupt on,
// no pin enabled and the DMCUB in reset), and interrupts taken on other threads across suspend / resume cycles.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <map>
#include <thread>
#include <utility>
#include <vector>
#include "FakeAmdNavi2xDisplay.hpp"
#include "FakeAmdDisplayDmub.hpp"
#include "FakeAmdDisplaySmu.hpp"
#include "FakeAmdDisplayVbios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClockRequests.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayEngine.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi2x;
using namespace drivertest;
using amd_display::AmdDisplayIrqKind;
using amd_display_test::FakeAmdDisplayVbios;
using namespace navi2xdisplaytest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = amd_display::AmdDisplayReg;
using Fd = amd_display::AmdDisplayField;
using S = amd_display::AmdDisplayStatus;


uint16_t u16_at(const std::vector<uint8_t>& b, size_t at) { return uint16_t(b[at] | b[at + 1] << 8); }

void test_identity() {
  DisplayIdentity d;
  CHECK(display_identity(identity_of(Chip::kNavi21, 3, 0, 0), 0x73BF, 0, &d) == S::Ok);
  CHECK(d.identity.version == amd_display::AmdDisplayVersion::Dcn30 && d.resources.otgs == 6 && d.resources.hpds == 6);
  CHECK(display_identity(identity_of(Chip::kNavi23, 3, 0, 2), 0x73FF, 0, &d) == S::Ok && d.identity.version == amd_display::AmdDisplayVersion::Dcn302);
  CHECK(d.resources.otgs == 5);
  CHECK(display_identity(identity_of(Chip::kNavi24, 3, 0, 3), 0x743F, 0, &d) == S::Ok && d.identity.version == amd_display::AmdDisplayVersion::Dcn303);
  CHECK(d.resources.otgs == 2);
  // The table's bases take the place of the defaults for the segments it lists.
  Navi2xIdentity listed = identity_of(Chip::kNavi21, 3, 0, 0);
  listed.dcn_bases[0] = 0x12;
  listed.dcn_bases[1] = 0xC0;
  listed.dcn_bases[2] = 0x34C1;
  listed.dcn_base_count = 3;
  CHECK(display_identity(listed, 0x73BF, 0, &d) == S::Ok && d.segments.base[2] == 0x34C1 && d.segments.known[2]);
  const amd_display::AmdDisplaySegmentBases defaults = amd_display::amd_display_default_segments(d.identity);
  CHECK(d.segments.base[3] == defaults.base[3]);
  // Refused: an APU (Van Gogh: the APU mailbox), no display block, a DCN version that is not 3.0.x, no chip.
  d.resources.otgs = 9;
  CHECK(display_identity(identity_of(Chip::kVanGogh, 3, 0, 1), 0x163F, 0, &d) == S::NotSupported && d.resources.otgs == 0);
  CHECK(display_identity(identity_of(Chip::kNavi21, 0, 0, 0), 0x73BF, 0, &d) == S::NotSupported);
  CHECK(display_identity(identity_of(Chip::kNavi21, 3, 1, 2), 0x73BF, 0, &d) == S::NotSupported);
  Navi2xIdentity none;
  CHECK(display_identity(none, 0, 0, &d) == S::NotSupported);
}

void test_sources_and_watermarks() {
  const DisplayIrqSources sources = display_irq_sources(amd_display::AmdDisplayVersion::Dcn30, 6, 6);
  CHECK(sources.count > 0);
  for (uint32_t i = 1; i < sources.count; ++i) CHECK(sources.source[i - 1] < sources.source[i]);
  const Optional<amd_display::AmdDisplayIrqRoute> hpd = amd_display::amd_display_irq_route(amd_display::AmdDisplayVersion::Dcn30, AmdDisplayIrqKind::Hpd, 0);
  CHECK(hpd.has_value());
  bool found = false;
  for (uint8_t s : sources.view()) found |= hpd.has_value() && s == hpd->src_id;
  CHECK(found);
  // No DMCUB outbox source on DCN 3.0.
  CHECK(!amd_display::amd_display_irq_route(amd_display::AmdDisplayVersion::Dcn30, AmdDisplayIrqKind::DmcubOutbox1, 0).has_value());
  CHECK(display_irq_sources(amd_display::AmdDisplayVersion::Dcn30, 0, 0).count == 0);

  WatermarkSet sets[kWatermarkSets];
  display_watermark_sets(kUclkLevel0Mhz, sets);
  CHECK(sets[0].valid && !sets[1].valid && sets[2].valid && sets[3].valid);
  CHECK(sets[0].kind == WatermarkKind::kClockRange && sets[2].kind == WatermarkKind::kDummyPstate && sets[3].kind == WatermarkKind::kMall);
  std::vector<uint8_t> table(kWatermarkTableBytes, 0xEE);
  CHECK(write_watermark_table(sets, ByteView(table.data(), table.size())));
  // WatermarkRow[WM_SOCCLK] stays zero; row [WM_DCEFCLK][i] at (4 + i) x 12.
  for (uint32_t i = 0; i < 48; ++i) CHECK(table[i] == 0);
  for (uint32_t s = 0; s < 4; ++s) {
    const size_t row = (4 + s) * 12;
    if (s == 1) {
      for (uint32_t i = 0; i < 12; ++i) CHECK(table[row + i] == 0);
      continue;
    }
    CHECK(u16_at(table, row) == 0 && u16_at(table, row + 2) == 0xFFFF && u16_at(table, row + 4) == kUclkLevel0Mhz && u16_at(table, row + 6) == 0xFFFF);
    CHECK(table[row + 8] == s && table[row + 9] == uint8_t(sets[s].kind) && table[row + 10] == 0 && table[row + 11] == 0);
  }
  for (size_t i = 96; i < kWatermarkTableBytes; ++i) CHECK(table[i] == 0);
  std::vector<uint8_t> small(kWatermarkTableBytes - 1, 0xEE);
  CHECK(!write_watermark_table(sets, ByteView(small.data(), small.size())) && small[0] == 0xEE);

  uint64_t bytes = 0;
  const std::vector<uint8_t> file = fake_dmub_file(FakeDmubFileSpec{});
  CHECK(dmub_buffer_bytes(ConstByteView(file.data(), file.size()), 0x10000, &bytes) && bytes != 0 && (bytes & 0xFFF) == 0);
  std::vector<uint8_t> cut(file.begin(), file.begin() + 64);
  CHECK(!dmub_buffer_bytes(ConstByteView(cut.data(), cut.size()), 0x10000, &bytes) && bytes == 0);
}

void test_start_stop() {
  Rig rig;
  AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  DisplayEngineReport report;
  const S status = engine.start(rig.setup(), &report);
  CHECK(status == S::Ok && report.failed == DisplayStep::kNone);
  if (status != S::Ok) printf("  start: step %s status %u dmub %u clock %u\n", display_step_name(report.failed), unsigned(report.status),
                              unsigned(report.dmub), unsigned(report.clock));
  CHECK(engine.running() && !engine.suspended());
  // The DMCUB: booted, released, PSP version in SCRATCH15, the VBIOS copied to window 3.
  CHECK((report.dmub_boot_status & amd_display::kDmubBootMailboxReady) != 0 && engine.dmub().started());
  CHECK(rig.get(Fd::DmcubCntl2_DmcubSoftReset) == 0 && rig.mmio.peek(rig.at(R::DmcubScratch, 15)) == (kPspVersion & 0x001100FF));
  // Step 1: DENTIST read with the VBIOS VCO.
  CHECK(report.dispclk_did == 0x20 && report.dispclk_khz == 450'000 && report.dppclk_did == 0x40 && report.dppclk_khz == 225'000);
  // Steps 3 and 5 through the VBIOS: golden init (the DMCUB did no optimised init), then both PHYs.
  CHECK(rig.vbios.index_of("gate 1 init") < rig.vbios.index_of("phy 0 init") && rig.vbios.index_of("phy 0 init") < rig.vbios.index_of("phy 1 init"));
  CHECK(rig.vbios.index_of("phy 1 init") < rig.vbios.calls.size());
  // Step 14: UCLK level 0, then the table address and the transfer of TABLE_WATERMARKS.
  CHECK(rig.smu_ids() == std::vector<uint32_t>({0x0B, 0x05, 0x06, 0x08}));
  if (rig.smu.seen.size() == 4) {
    const int32_t uclk = amd_display::amd_display_pp_clock_id(amd_display::AmdDisplayVersion::Dcn30, amd_display::AmdPpClock::Uclk);
    CHECK(uclk == 2 && rig.smu.seen[0].args[0] == uint32_t(uclk) << 16);
    CHECK(rig.smu.seen[1].args[0] == uint32_t(kWatermarkGpu >> 32) && rig.smu.seen[2].args[0] == uint32_t(kWatermarkGpu));
    CHECK(rig.smu.seen[3].args[0] == kWatermarkTableId);
  }
  CHECK(report.min_uclk_mhz == kUclkLevel0Mhz && report.watermark_sets == 0xD);
  CHECK(u16_at(rig.watermarks, 48 + 4) == kUclkLevel0Mhz && rig.watermarks[48 + 9] == uint8_t(WatermarkKind::kClockRange));
  // The HPD pins: enabled with the debounce of their connector, interrupts armed; the short pulse only on the DP link.
  CHECK(report.hpd_pins == 0x3);
  CHECK(rig.get(Fd::DcHpdControl_DcHpdEn, 0) == 1 && rig.get(Fd::DcHpdControl_DcHpdEn, 1) == 1 && rig.get(Fd::DcHpdControl_DcHpdEn, 2) == 0);
  CHECK(rig.get(Fd::DcHpdToggleFiltCntl_DcHpdConnectIntDelay, 0) == 8 && rig.get(Fd::DcHpdToggleFiltCntl_DcHpdDisconnectIntDelay, 0) == 0);
  CHECK(rig.get(Fd::DcHpdToggleFiltCntl_DcHpdConnectIntDelay, 1) == 50 && rig.get(Fd::DcHpdToggleFiltCntl_DcHpdDisconnectIntDelay, 1) == 10);
  CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 0) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 1) == 1);
  CHECK(rig.get(Fd::DcHpdIntControl_DcHpdRxIntEn, 0) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdRxIntEn, 1) == 0);
  // A second start while running is refused.
  DisplayEngineReport again;
  CHECK(engine.start(rig.setup(), &again) == S::BadArgument && again.failed == DisplayStep::kSetup && engine.running());

  // Interrupts: an HPD entry is acknowledged and re-armed with the sense; a vblank entry after set_vblank; foreign entries are ignored.
  const amd_display::AmdDisplayVersion v = rig.identity.identity.version;
  const Optional<amd_display::AmdDisplayIrqRoute> hpd1 = amd_display::amd_display_irq_route(v, AmdDisplayIrqKind::Hpd, 1);
  CHECK(hpd1.has_value());
  rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 1);
  if (hpd1.has_value()) {
    const Optional<AmdNavi2xDisplayEngine::Event> event = engine.handle_interrupt(hpd1->client, hpd1->src_id, hpd1->ctx_id == 0xFF ? 0 : hpd1->ctx_id);
    CHECK(event.has_value() && event->irq.kind == AmdDisplayIrqKind::Hpd && event->irq.instance == 1 && event->connected);
    CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntPolarity, 1) == 0);   // re-armed for the disconnect
  }
  CHECK(!engine.handle_interrupt(0x0A, 0x09, 0).has_value());        // another client
  CHECK(engine.set_vblank(2, true) == S::Ok && rig.get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, 2) == 1);
  CHECK(engine.set_vblank(6, true) == S::BadArgument);
  const Optional<amd_display::AmdDisplayIrqRoute> vupdate = amd_display::amd_display_irq_route(v, AmdDisplayIrqKind::VUpdateNoLock, 2);
  if (vupdate.has_value()) {
    const Optional<AmdNavi2xDisplayEngine::Event> event =
        engine.handle_interrupt(vupdate->client, vupdate->src_id, vupdate->ctx_id == 0xFF ? 0 : vupdate->ctx_id);
    CHECK(event.has_value() && event->irq.kind == AmdDisplayIrqKind::VUpdateNoLock && event->irq.instance == 2);
  }

  // Stop: nothing left on, the DMCUB stopped (STOP_FW) and held in reset; a second stop is harmless; the engine ignores interrupts.
  const uint32_t gpints = rig.dmub.gpints.load();
  engine.stop();
  CHECK(!engine.running() && rig.quiet() && rig.dmub.gpints.load() > gpints);
  engine.stop();
  CHECK(rig.quiet());
  if (hpd1.has_value()) CHECK(!engine.handle_interrupt(hpd1->client, hpd1->src_id, 1).has_value());
  CHECK(engine.set_vblank(0, true) == S::NotSupported);
  // After stop() there is no setup to resume.
  DisplayEngineReport resumed;
  CHECK(engine.resume(&resumed) == S::NotSupported && resumed.failed == DisplayStep::kNotRunning);
}

void test_suspend_resume() {
  Rig rig;
  AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  DisplayEngineReport report;
  CHECK(engine.suspend() == S::NotSupported);
  CHECK(engine.start(rig.setup(), &report) == S::Ok);
  CHECK(engine.set_vblank(4, true) == S::Ok);
  CHECK(engine.resume(&report) == S::NotSupported && engine.running());   // running: nothing to resume
  CHECK(engine.suspend() == S::Ok && engine.suspended() && !engine.running() && rig.quiet());
  CHECK(engine.suspend() == S::NotSupported);
  // Resume repeats section 7: the DMCUB boots again, the watermark table goes to the SMU again, the pins come back.
  const size_t messages = rig.smu.seen.size();
  rig.vbios.calls.clear();
  CHECK(engine.resume(&report) == S::Ok && engine.running() && !engine.suspended());
  CHECK(rig.smu.seen.size() == messages + 4 && rig.vbios.index_of("phy 0 init") < rig.vbios.calls.size());
  CHECK(rig.get(Fd::DcHpdControl_DcHpdEn, 0) == 1 && rig.get(Fd::DmcubCntl2_DmcubSoftReset) == 0);
  CHECK(rig.get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, 4) == 0);   // vblank is the caller's to ask for again
  // A resume that fails (the SMU refuses now) leaves the engine down and quiet; the next resume, with the SMU back, works.
  CHECK(engine.suspend() == S::Ok);
  rig.refuse_dpm = true;
  CHECK(engine.resume(&report) != S::Ok && report.failed == DisplayStep::kBringUp && !engine.running() && rig.quiet());
  rig.refuse_dpm = false;
  CHECK(engine.resume(&report) == S::Ok && engine.running());
  engine.stop();
  CHECK(rig.quiet());
}

void test_failures() {
  // Setup refusals: nothing is touched.
  {
    Rig rig;
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    auto refused = [&](DisplayEngineSetup s) {
      const size_t writes = rig.mmio.write_count();
      const bool ok = engine.start(s, &report) == S::BadArgument && report.failed == DisplayStep::kSetup && rig.mmio.write_count() == writes;
      return ok && !engine.running();
    };
    DisplayEngineSetup s = rig.setup();
    s.links = nullptr;
    CHECK(refused(s));
    s = rig.setup();
    s.crystal_khz = 0;
    CHECK(refused(s));
    s = rig.setup();
    s.dentist_vco_khz = 0;
    CHECK(refused(s));
    s = rig.setup();
    s.dmcub_file = ConstByteView();
    CHECK(refused(s));
    s = rig.setup();
    s.dmub_gpu_address = kDmubGpu + 0x80;
    CHECK(refused(s));
    s = rig.setup();
    s.watermark_table = ByteView(rig.watermarks.data(), kWatermarkTableBytes - 1);
    CHECK(refused(s));
    s = rig.setup();
    s.watermark_gpu_address = 0;
    CHECK(refused(s));
    s = rig.setup();
    s.dmub_memory = ByteView();
    CHECK(refused(s));
  }
  // An engine built for an identity the chip does not have (an APU's) refuses before any write.
  {
    Rig rig;
    DisplayIdentity apu = rig.identity;
    apu.identity.version = amd_display::AmdDisplayVersion::Dcn301;
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, apu, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::NotSupported && report.failed == DisplayStep::kSetup && rig.mmio.write_count() == 0);
  }
  // A DMCUB file that does not add up, a buffer smaller than its layout: refused at the file step, the DMCUB untouched.
  {
    Rig rig;
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    DisplayEngineSetup s = rig.setup();
    std::vector<uint8_t> cut(rig.dmcub_file.begin(), rig.dmcub_file.begin() + 300);
    s.dmcub_file = ConstByteView(cut.data(), cut.size());
    CHECK(engine.start(s, &report) == S::BadArgument && report.failed == DisplayStep::kFirmware &&
          report.image != amd_display::AmdDisplayDmubImageError::Ok && rig.dmub.gpints.load() == 0);
    // A bit flip in the inst_const size field.
    std::vector<uint8_t> flipped = rig.dmcub_file;
    flipped[35] ^= 0x40;
    s.dmcub_file = ConstByteView(flipped.data(), flipped.size());
    CHECK(engine.start(s, &report) != S::Ok && report.failed == DisplayStep::kFirmware);
    s = rig.setup();
    s.dmub_memory = ByteView(rig.dmub_memory.data(), rig.dmub_memory.size() - 4096);
    CHECK(engine.start(s, &report) == S::BadArgument && report.failed == DisplayStep::kSetup && !engine.running());
  }
  // The display has no DMCUB (CC_DC_PIPE_DIS.DC_DMCUB_ENABLE = 0).
  {
    Rig rig;
    rig.set(Fd::CcDcPipeDis_DcDmcubEnable, 0);
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::NotSupported && report.failed == DisplayStep::kDmub &&
          report.dmub == amd_display::DmubStatus::NotSupported && !engine.running());
    CHECK(rig.vbios.calls.empty() && rig.smu.seen.empty());
  }
  // The DMCUB never boots.
  {
    Rig rig;
    rig.dmub.boot = false;
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::Timeout && report.failed == DisplayStep::kDmub &&
          report.dmub == amd_display::DmubStatus::Timeout && rig.quiet() && rig.vbios.calls.empty());
  }
  // A VBIOS table fails in the bring-up.
  {
    Rig rig;
    rig.vbios.fail_on = "phy 1";
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) != S::Ok && report.failed == DisplayStep::kBringUp && rig.quiet() && rig.smu.seen.empty());
  }
  // The SMU refuses the DPM query, then the transfer.
  {
    Rig rig;
    rig.refuse_dpm = true;
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::Failed && report.failed == DisplayStep::kBringUp &&
          report.clock != amd_display::ClockStatus::Ok && rig.quiet() && rig.smu_ids() == std::vector<uint32_t>({0x0B}));
  }
  {
    Rig rig;
    rig.smu.answer = [](const FakeAmdDisplaySmu::Message& m) {
      FakeAmdDisplaySmu::Reply reply;
      reply.value = m.id == 0x0B ? kUclkLevel0Mhz : 0;
      reply.response = m.id == 0x08 ? 0xFD : 1;   // the transfer: rejected (prerequisite)
      return reply;
    };
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) != S::Ok && report.failed == DisplayStep::kBringUp && report.watermark_sets == 0 && rig.quiet());
  }
  // A memory level above 0xFFFF MHz cannot go into the table.
  {
    Rig rig;
    rig.smu.answer = [](const FakeAmdDisplaySmu::Message&) {
      FakeAmdDisplaySmu::Reply reply;
      reply.value = 0x10000;
      return reply;
    };
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::BadArgument && report.failed == DisplayStep::kBringUp && rig.smu.seen.size() == 1);
  }
  // A link whose HPD pin the chip does not have (DCN 3.0 has six): the pin enabled before it is taken back.
  {
    Rig rig;
    rig.links.links[1].transmitter.hpd = 6;
    rig.links.links[1].transmitter.transmitter = 1;
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::BadArgument && report.failed == DisplayStep::kHpd && !engine.running() && rig.quiet());
  }
  // A dead device: every register reads all ones.
  {
    Rig rig;
    rig.mmio.set_dead(true);
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) != S::Ok && !engine.running());
  }
}

// DCN 3.0.2 (Navi 23) and 3.0.3 (Navi 24) through DisplayCore's tables as they are today: the 3.0.2 table lists six HUBP instances for
// five pipes, so 7.2 step 8 meets a DPP 5 that does not exist; the 3.0.3 table has no DC_IP_REQUEST_CNTL or DOMAIN*_PG_* registers and
// step 7 asks for them (integration request R13 in the status file). The engine reports the refusal as the bring-up's and leaves the
// hardware quiet; it never reports the display as started. When DisplayCore's tables are fixed these become successful starts.
void test_other_dcn30_versions() {
  const std::pair<Chip, uint8_t> chips[] = {{Chip::kNavi23, 2}, {Chip::kNavi24, 3}};
  for (const auto& [chip, revision] : chips) {
    Rig rig(chip, revision);
    AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::MissingRegister && report.failed == DisplayStep::kBringUp && !engine.running());
    CHECK(rig.quiet() && rig.smu.seen.empty() && (report.dmub_boot_status & amd_display::kDmubBootMailboxReady) != 0);
  }
}

// Interrupts arrive on two threads while the device's thread suspends and resumes the engine 50 times: every entry is either ignored
// (the engine is down) or decoded as the HPD it is, and the engine ends quiet.
void test_threads() {
  Rig rig;
  AmdNavi2xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  DisplayEngineReport report;
  CHECK(engine.start(rig.setup(), &report) == S::Ok);
  const Optional<amd_display::AmdDisplayIrqRoute> route =
      amd_display::amd_display_irq_route(rig.identity.identity.version, AmdDisplayIrqKind::Hpd, 0);
  CHECK(route.has_value());
  if (!route.has_value()) return;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> decoded{0}, wrong{0};
  auto taker = [&]() {
    while (!done.load()) {
      const Optional<AmdNavi2xDisplayEngine::Event> event = engine.handle_interrupt(route->client, route->src_id, route->ctx_id == 0xFF ? 0 : route->ctx_id);
      if (!event.has_value()) continue;
      decoded++;
      if (event->irq.kind != AmdDisplayIrqKind::Hpd || event->irq.instance != 0) wrong++;
    }
  };
  std::thread a(taker), b(taker);
  uint32_t failures = 0;
  for (int i = 0; i < 50; ++i) {
    failures += engine.suspend() != S::Ok;
    DisplayEngineReport r;
    failures += engine.resume(&r) != S::Ok;
  }
  done = true;
  a.join();
  b.join();
  CHECK(failures == 0 && wrong.load() == 0 && engine.running());
  engine.stop();
  CHECK(rig.quiet());
}

}  // namespace

int main() {
  test_identity();
  test_sources_and_watermarks();
  test_start_stop();
  test_suspend_resume();
  test_failures();
  test_other_dcn30_versions();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi2xDisplayEngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xDisplayEngineTest: all passed\n");
  return 0;
}
