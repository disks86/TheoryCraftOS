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

// The DCN 4.0.1 display engine of Navi 4x (AmdNavi4xDisplayEngine, AmdNavi4xDisplayVbios's pure parts) on a register model with
// DisplayCore's DMCUB and display-mailbox models and a recording VBIOS: the identity from the discovery entry, the IH sources, the SMU 14
// watermark table, a whole start (DMCUB windows and boot on the PSP and backdoor paths, the 7.2 steps with this unit's hooks, the SMU
// messages of step 14, the HPD pins with their debounce and interrupts, the outbox interrupt), interrupt decoding and acknowledgement
// with the outbox notifications drained, vblank, stop, suspend and resume, every failure path (each leaves no interrupt on, no pin
// enabled and the DMCUB in reset), and interrupts taken on other threads across suspend / resume cycles.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdNavi4xDisplay.hpp"

using namespace navi4xdisplaytest;
using amd_display::AmdDisplayIrqKind;
using amd_display::AmdDisplayVersion;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t route(AmdDisplayIrqKind kind, uint32_t instance) {
  const Optional<amd_display::AmdDisplayIrqRoute> r = amd_display::amd_display_irq_route(AmdDisplayVersion::Dcn401, kind, instance);
  return r.has_value() ? r->src_id : 0xFFFFFFFFu;
}
uint32_t context(AmdDisplayIrqKind kind, uint32_t instance) {
  const Optional<amd_display::AmdDisplayIrqRoute> r = amd_display::amd_display_irq_route(AmdDisplayVersion::Dcn401, kind, instance);
  return r.has_value() ? r->ctx_id : 0xFFFFFFFFu;
}

void test_identity() {
  DisplayIdentity d;
  amd_core::IpEntry dce = dce_entry(4, 1, 0);
  CHECK(display_identity(&dce, 0x7550, 0x40, &d) == S::Ok);
  CHECK(d.identity.version == AmdDisplayVersion::Dcn401);
  CHECK(d.resources.otgs == 4 && d.resources.hpds == 4 && d.resources.dig_link_encoders == 4);
  CHECK(display_hpd_a_dword(d) == d.segments.base[kDcGpioHpdASegment] + kDcGpioHpdADword && d.segments.known[kDcGpioHpdASegment]);
  // The table's bases take the place of the defaults for the segments it lists.
  dce.base[0] = 0x12;
  dce.base[1] = 0xC0;
  dce.base[2] = 0x34C1;
  dce.base_count = 3;
  CHECK(display_identity(&dce, 0x7550, 0x40, &d) == S::Ok && d.segments.base[2] == 0x34C1 && d.segments.known[2]);
  CHECK(display_hpd_a_dword(d) == 0x34C1 + 0x28F5);
  const amd_display::AmdDisplaySegmentBases defaults = amd_display::amd_display_default_segments(d.identity);
  CHECK(d.segments.base[3] == defaults.base[3]);
  // Refused: no entry, DCN 3.2 (IP 3.2.0), DCN 4.2 (IP 4.2.0); the output is cleared.
  d.resources.otgs = 9;
  CHECK(display_identity(nullptr, 0x7550, 0x40, &d) == S::NotSupported && d.resources.otgs == 0);
  amd_core::IpEntry other = dce_entry(3, 2, 0);
  CHECK(display_identity(&other, 0x7550, 0x40, &d) == S::NotSupported);
  other = dce_entry(4, 2, 0);
  CHECK(display_identity(&other, 0x7550, 0x40, &d) == S::NotSupported);
  DisplayIdentity unknown;
  CHECK(display_hpd_a_dword(unknown) == 0);
}

void test_sources_and_watermarks() {
  const DisplayIrqSources sources = display_irq_sources(AmdDisplayVersion::Dcn401, 4, 4);
  CHECK(sources.count >= 3);
  for (uint32_t i = 1; i < sources.count; ++i) CHECK(sources.source[i - 1] < sources.source[i]);
  // 14: VUPDATE_NO_LOCK 0x57 + n, HPD 0x09, the DMCUB outbox 0x68.
  CHECK(route(AmdDisplayIrqKind::VUpdateNoLock, 0) == 0x57 && route(AmdDisplayIrqKind::VUpdateNoLock, 3) == 0x5A);
  CHECK(route(AmdDisplayIrqKind::Hpd, 0) == 0x09 && route(AmdDisplayIrqKind::DmcubOutbox1, 0) == 0x68);
  bool vupdate3 = false, hpd = false, outbox = false;
  for (uint8_t s : sources.view()) {
    vupdate3 |= s == 0x5A;
    hpd |= s == 0x09;
    outbox |= s == 0x68;
  }
  CHECK(vupdate3 && hpd && outbox);
  CHECK(display_irq_sources(AmdDisplayVersion::Dcn401, 0, 0).count == 1);   // only the outbox

  std::vector<uint8_t> table(kWatermarkTableBytes + 8, 0xEE);
  uint32_t rows = 0;
  CHECK(write_watermark_table(ByteView(table.data(), table.size()), &rows));
  CHECK(rows == 0x5);
  // Row 0: WmSetting 0, CLOCK_RANGE; row 2: WmSetting 2, DUMMY_PSTATE; the rest of the 112 bytes zero, the bytes after untouched.
  CHECK(table[0] == 0 && table[1] == 0 && table[2] == 0 && table[3] == 0);
  CHECK(table[8] == 2 && table[9] == 1 && table[10] == 0 && table[11] == 0);
  for (size_t i = 4; i < 8; ++i) CHECK(table[i] == 0);
  for (size_t i = 12; i < kWatermarkTableBytes; ++i) CHECK(table[i] == 0);
  CHECK(table[kWatermarkTableBytes] == 0xEE);
  std::vector<uint8_t> small(kWatermarkTableBytes - 1, 0xEE);
  CHECK(!write_watermark_table(ByteView(small.data(), small.size()), &rows) && rows == 0 && small[0] == 0xEE);

  Rig rig;
  uint64_t bytes = 0;
  CHECK(dmub_buffer_bytes(ConstByteView(rig.dmcub_file.data(), rig.dmcub_file.size()), uint32_t(rig.vbios_image.size()), &bytes));
  CHECK(bytes == rig.layout.total_bytes && bytes % 4096 == 0);
  CHECK(!dmub_buffer_bytes(ConstByteView(rig.dmcub_file.data(), 16), 0, &bytes) && bytes == 0);
}

void test_links() {
  // PHY of an encoder object: UNIPHY (A, B) and UNIPHY1 (C, D) under both id sets; UNIPHY2 and other objects refused.
  uint8_t phy = 0xFF;
  CHECK(display_phy_of_encoder(0x211E, &phy) && phy == 0);
  CHECK(display_phy_of_encoder(0x221E, &phy) && phy == 1);
  CHECK(display_phy_of_encoder(0x2120, &phy) && phy == 2);
  CHECK(display_phy_of_encoder(0x2220, &phy) && phy == 3);
  CHECK(display_phy_of_encoder(0x2101, &phy) && phy == 0);
  CHECK(display_phy_of_encoder(0x2202, &phy) && phy == 3);
  phy = 0xFF;
  CHECK(!display_phy_of_encoder(0x2121, &phy) && phy == 0xFF);   // UNIPHY2: PHYs E/F do not exist on DCN 4.0.1
  CHECK(!display_phy_of_encoder(0x2103, &phy));
  CHECK(!display_phy_of_encoder(0x231E, &phy));                  // enum 3
  CHECK(!display_phy_of_encoder(0x311E, &phy));                  // not an encoder object
  amd_display::AmdVbiosEncoderMode mode;
  CHECK(display_encoder_mode(amd_atom::AtomConnectorType::Edp, &mode) && mode == amd_display::AmdVbiosEncoderMode::DisplayPort);
  CHECK(display_encoder_mode(amd_atom::AtomConnectorType::HdmiB, &mode) && mode == amd_display::AmdVbiosEncoderMode::Hdmi);
  CHECK(display_encoder_mode(amd_atom::AtomConnectorType::DviI, &mode) && mode == amd_display::AmdVbiosEncoderMode::Dvi);
  CHECK(!display_encoder_mode(amd_atom::AtomConnectorType::Unknown, &mode));
  CHECK(display_hpd_connector(amd_atom::AtomConnectorType::Edp) == amd_display::AmdDisplayHpdConnector::Edp);
  CHECK(display_hpd_connector(amd_atom::AtomConnectorType::DisplayPort) == amd_display::AmdDisplayHpdConnector::DisplayPort);
  amd_atom::AtomFwGpioPin pin;
  pin.register_index = 0x5000 + kDcGpioHpdADword;
  uint8_t hpd = 0xFF;
  pin.bit_shift = 16;
  CHECK(display_hpd_pin_of_gpio(pin, 0x5000 + kDcGpioHpdADword, &hpd) && hpd == 2);
  pin.bit_shift = 26;   // HPD5: DCN 4.0.1 has four lines
  hpd = 0xFF;
  CHECK(!display_hpd_pin_of_gpio(pin, 0x5000 + kDcGpioHpdADword, &hpd) && hpd == 0xFF);
  pin.bit_shift = 0;
  CHECK(!display_hpd_pin_of_gpio(pin, 0x5001 + kDcGpioHpdADword, &hpd));
  Rig rig;
  CHECK(rig.links.hpd_pins() == 0x3);
  amd_display::AmdVbiosTransmitter storage[kMaxDisplayLinks];
  const ArrayView<const amd_display::AmdVbiosTransmitter> t = rig.links.transmitters(storage);
  CHECK(t.size() == 3 && t[2].transmitter == 2 && t[1].mode == amd_display::AmdVbiosEncoderMode::Hdmi);
}

void test_start() {
  Rig rig;
  AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  const DisplayEngineSetup setup = rig.setup();
  DisplayEngineReport report;
  const S status = engine.start(setup, &report);
  CHECK(status == S::Ok);
  if (status != S::Ok) printf("  start failed at %s (%u), dmub %u, clock %u\n", display_step_name(report.failed), unsigned(report.status),
                              unsigned(report.dmub), unsigned(report.clock));
  CHECK(engine.running() && report.failed == DisplayStep::kNone);
  // 8.1: the DMCUB booted on the PSP path, its release wrote the PSP version mask.
  CHECK((report.dmub_boot_status & 0x3) == 0x3 && !report.dmub_backdoor);
  CHECK(rig.get(Fd::DmcubCntl_DmcubEnable) == 1);
  CHECK(uint32_t(rig.mmio.peek(rig.at(R::DmcubScratch, 15))) == (kPspVersion & 0x001100FF));
  // The VBIOS in window 3.
  CHECK(rig.dmub_memory[rig.layout.window[3].offset] == 0x5A);
  // 7.2 step 1: DENTIST read.
  CHECK(report.dispclk_did == 0x20 && report.dispclk_khz == 450'000 && report.dppclk_did == 0x40 && report.dppclk_khz == 225'000);
  // Step 3 (no optimised init) and step 5 (each link's transmitter INIT).
  CHECK(report.bring_up.golden_init && rig.vbios.index_of("gate 1 init") != SIZE_MAX);
  CHECK(rig.vbios.index_of("phy 0 init") != SIZE_MAX && rig.vbios.index_of("phy 1 init") != SIZE_MAX && rig.vbios.index_of("phy 2 init") != SIZE_MAX);
  // Step 14: the table and the three messages with their arguments.
  CHECK(report.watermark_rows == 0x5);
  CHECK(rig.watermarks[8] == 2 && rig.watermarks[9] == 1 && rig.watermarks[20] == 0);
  const uint32_t high = rig.ids.message_id(amd_display::AmdSmuMsg::SetDramAddrHigh);
  const uint32_t low = rig.ids.message_id(amd_display::AmdSmuMsg::SetDramAddrLow);
  const uint32_t transfer = rig.ids.message_id(amd_display::AmdSmuMsg::TransferTableDram2Smu);
  CHECK(high != 0 && low != 0 && transfer != 0);
  CHECK(rig.smu.seen.size() == 3);
  if (rig.smu.seen.size() == 3) {
    CHECK(rig.smu.seen[0].id == high && rig.smu.seen[0].args[0] == uint32_t(kWatermarkGpu >> 32));
    CHECK(rig.smu.seen[1].id == low && rig.smu.seen[1].args[0] == uint32_t(kWatermarkGpu));
    CHECK(rig.smu.seen[2].id == transfer && rig.smu.seen[2].args[0] == kWatermarkTableId);
  }
  // Step 15 and the pins: HPD 1 (DP) with the short pulse, HPD 2 (HDMI) without, the eDP pin untouched; the outbox interrupt on.
  CHECK(report.hpd_pins == 0x3 && report.outbox);
  CHECK(rig.get(Fd::DcHpdControl_DcHpdEn, 0) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 0) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdRxIntEn, 0) == 1);
  CHECK(rig.get(Fd::DcHpdControl_DcHpdEn, 1) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 1) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdRxIntEn, 1) == 0);
  CHECK(rig.get(Fd::DcHpdControl_DcHpdEn, 2) == 0 && rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 2) == 0);
  CHECK(rig.get(Fd::DmcubInterruptEnable_DmcubOutbox1ReadyIntEn) == 1);
  // A second start while running is refused and changes nothing.
  DisplayEngineReport again;
  CHECK(engine.start(setup, &again) == S::BadArgument && again.failed == DisplayStep::kSetup && engine.running());
  engine.stop();
  CHECK(!engine.running() && rig.quiet());
  engine.stop();   // safe to repeat
  CHECK(rig.quiet());
}

void test_backdoor() {
  // Without the PSP, the buffer must be in video memory (CW0 / CW1 are frame-buffer offsets).
  {
    Rig rig;
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineSetup setup = rig.setup();
    setup.psp_loaded = false;
    DisplayEngineReport report;
    CHECK(engine.start(setup, &report) == S::BadArgument && report.failed == DisplayStep::kSetup);
    CHECK(rig.dmub.gpints.load() == 0 && rig.quiet() && rig.dmub_memory[0] == 0xCC);
  }
  Rig rig;
  AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  DisplayEngineSetup setup = rig.setup();
  setup.psp_loaded = false;
  setup.dmub_in_vram = true;
  setup.fb_base = 0x0000'0080'0000'0000ull;
  setup.fb_offset = 0x1000'0000ull;
  DisplayEngineReport report;
  CHECK(engine.start(setup, &report) == S::Ok && report.dmub_backdoor);
  // inst_const (without the PSP header) copied into window 0 by the driver; CW0 programmed at the frame-buffer offset.
  CHECK(rig.dmub_memory[rig.layout.window[0].offset] == 0xC0 && rig.dmub_memory[rig.layout.window[0].offset + 1] == 0xC1);
  const uint64_t cw0 = kDmubGpu + rig.layout.window[0].offset - setup.fb_base + setup.fb_offset;
  CHECK(uint32_t(rig.mmio.peek(rig.at(R::DmcubRegion3CwOffset, 0))) == uint32_t(cw0));
  engine.stop();
  CHECK(rig.quiet());
}

// 7.2 steps 5 and 6 on the DCN 4.0.1 DIO registers: a DP display the firmware lit on DIG 0 (front end 1, FEC active) is noted and its
// stream blanked at the next vertical blank before the steer FIFO is reset; an HDMI DIG left on is noted and not blanked.
void test_firmware_display() {
  Rig rig;
  const uint64_t seg2 = rig.identity.segments.base[2];
  auto reg = [seg2](uint32_t dword, uint32_t n) { return (seg2 + dword + uint64_t(n) * 0x124) * 4; };
  rig.mmio.poke(reg(0x20BD, 0), 1);                 // DIG_BE_ENABLE
  rig.mmio.poke(reg(0x20BB, 0), 0);                 // DIG_BE_MODE: DP SST
  rig.mmio.poke(reg(0x20BC, 0), 0x2u << 8);         // DIG_FE_SOURCE_SELECT: front end 1
  rig.mmio.poke(reg(0x212D, 0), 1u << 6);           // DPHY_FEC_ACTIVE_STATUS
  rig.mmio.poke(reg(0x20BD, 1), 1);
  rig.mmio.poke(reg(0x20BB, 1), 3);                 // TMDS HDMI
  rig.mmio.poke(reg(0x20BC, 1), 0x1u << 8);
  rig.mmio.poke(reg(0x2122, 1), (1u << 16) | 1);    // stream 1 enabled and running
  rig.mmio.poke(reg(0x2122, 0), (1u << 16) | 1);    // stream 0 too (fed by the HDMI DIG: not touched)
  std::vector<uint32_t> order;
  bool steer_early = false;
  rig.mmio.define(reg(0x2122, 1)).on_write([&](uint64_t v) {
    order.push_back(uint32_t(v));
    if ((v & 1) == 0) rig.mmio.poke(reg(0x2122, 1), v & ~uint64_t(1u << 16));   // the stream stops
  });
  rig.mmio.define(reg(0x2123, 1)).on_write([&](uint64_t v) {
    if ((v & 2) != 0 && (rig.mmio.peek(reg(0x2122, 1)) & (1u << 16)) != 0) steer_early = true;
  });
  AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  DisplayEngineReport report;
  CHECK(engine.start(rig.setup(), &report) == S::Ok);
  CHECK(report.bring_up.enabled_digs == 0x3 && report.bring_up.fec_digs == 0x1 && report.bring_up.blanked_streams == 0x2);
  CHECK(order.size() == 1 && (order[0] & 0x301) == (2u << 8));   // DIS_DEFER 2, ENABLE 0
  CHECK(!steer_early && (rig.mmio.peek(reg(0x2123, 1)) & 2) != 0);
  CHECK((rig.mmio.peek(reg(0x2122, 0)) & 1) == 1 && (rig.mmio.peek(reg(0x2123, 0)) & 2) == 0);
  engine.stop();
  // A stream that never stops: step 6 times out after about 100 ms and the engine is left quiet.
  Rig stuck;
  const uint64_t s2 = stuck.identity.segments.base[2];
  stuck.mmio.poke((s2 + 0x20BD) * 4, 1);
  stuck.mmio.poke((s2 + 0x20BC) * 4, 0x1u << 8);
  stuck.mmio.poke((s2 + 0x2122) * 4, (1u << 16) | 1);
  stuck.mmio.define((s2 + 0x2122) * 4).on_write([&](uint64_t v) { stuck.mmio.poke((s2 + 0x2122) * 4, v | (1u << 16)); });
  AmdNavi4xDisplayEngine e2(stuck.mmio, stuck.time, stuck.identity, stuck.vbios);
  const uint64_t before = stuck.time.now_us();
  CHECK(e2.start(stuck.setup(), &report) == S::Timeout && report.failed == DisplayStep::kBringUp && stuck.quiet());
  CHECK(stuck.time.now_us() - before >= 100'000 && (stuck.mmio.peek((s2 + 0x2123) * 4) & 2) == 0);
}

void test_failures() {
  // Each failure names its step and leaves nothing on.
  {
    Rig rig;
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineSetup setup = rig.setup();
    setup.dmcub_file = ConstByteView(rig.dmcub_file.data(), 40);   // truncated
    DisplayEngineReport report;
    CHECK(engine.start(setup, &report) == S::BadArgument && report.failed == DisplayStep::kFirmware);
    CHECK(report.image != amd_display::AmdDisplayDmubImageError::Ok && rig.quiet());
  }
  {
    Rig rig;
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineSetup setup = rig.setup();
    setup.dmub_memory = ByteView(rig.dmub_memory.data(), rig.dmub_memory.size() - 4096);
    DisplayEngineReport report;
    CHECK(engine.start(setup, &report) == S::BadArgument && report.failed == DisplayStep::kSetup && rig.quiet());
  }
  {
    // Bad setups: no links, unaligned buffer, a short watermark table, no table address, no clocks.
    Rig rig;
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    DisplayEngineSetup setup = rig.setup();
    setup.links = nullptr;
    CHECK(engine.start(setup, &report) == S::BadArgument && report.failed == DisplayStep::kSetup);
    setup = rig.setup();
    setup.dmub_gpu_address += 0x40;
    CHECK(engine.start(setup, &report) == S::BadArgument);
    setup = rig.setup();
    setup.watermark_table = ByteView(rig.watermarks.data(), kWatermarkTableBytes - 1);
    CHECK(engine.start(setup, &report) == S::BadArgument);
    setup = rig.setup();
    setup.watermark_gpu_address = 0;
    CHECK(engine.start(setup, &report) == S::BadArgument);
    setup = rig.setup();
    setup.crystal_khz = 0;
    CHECK(engine.start(setup, &report) == S::BadArgument);
    CHECK(rig.dmub.gpints.load() == 0 && rig.quiet() && !engine.running());
  }
  {
    // 8.1 step 1: CC_DC_PIPE_DIS.DC_DMCUB_ENABLE = 0.
    Rig rig;
    rig.set(Fd::CcDcPipeDis_DcDmcubEnable, 0);
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::NotSupported && report.failed == DisplayStep::kDmub);
    CHECK(report.dmub == amd_display::DmubStatus::NotSupported && rig.quiet());
  }
  {
    // Step 8: the firmware never reports its boot status.
    Rig rig;
    rig.dmub.boot = false;
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::Timeout && report.failed == DisplayStep::kDmub);
    CHECK(report.dmub == amd_display::DmubStatus::Timeout && rig.quiet() && rig.vbios.calls.empty());
  }
  {
    // A VBIOS table that fails (the golden init of step 3).
    Rig rig;
    rig.vbios.fail_on = "gate 1 init";
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) != S::Ok && report.failed == DisplayStep::kBringUp && rig.quiet());
    CHECK(rig.smu.seen.empty());
  }
  {
    // Step 14: each of the three messages refused in turn.
    for (amd_display::AmdSmuMsg m : {amd_display::AmdSmuMsg::SetDramAddrHigh, amd_display::AmdSmuMsg::SetDramAddrLow,
                                     amd_display::AmdSmuMsg::TransferTableDram2Smu}) {
      Rig rig;
      rig.refuse_message = rig.ids.message_id(m);
      AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
      DisplayEngineReport report;
      CHECK(engine.start(rig.setup(), &report) != S::Ok && report.failed == DisplayStep::kBringUp);
      CHECK(report.clock != amd_display::ClockStatus::Ok && rig.quiet() && !engine.running());
      CHECK(rig.smu.seen.size() >= 1 && rig.smu.seen.back().id == rig.refuse_message);
    }
  }
  {
    // A link whose HPD pin is beyond the chip's four.
    Rig rig;
    rig.links.links[1].transmitter.hpd = 4;
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) != S::Ok);
    CHECK(report.failed == DisplayStep::kBringUp || report.failed == DisplayStep::kHpd);
    CHECK(rig.quiet() && !engine.running());
  }
  {
    // An engine of another version is refused before it touches anything.
    Rig rig;
    DisplayIdentity other = rig.identity;
    other.identity.version = AmdDisplayVersion::Dcn32;
    AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, other, rig.vbios);
    DisplayEngineReport report;
    CHECK(engine.start(rig.setup(), &report) == S::NotSupported && report.failed == DisplayStep::kSetup && rig.dmub.gpints.load() == 0);
  }
}

void test_interrupts() {
  Rig rig;
  AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  // Not running: nothing is decoded.
  CHECK(!engine.handle_interrupt(kDisplayIhClient, 0x09, 0).has_value());
  CHECK(engine.set_vblank(0, true) == S::NotSupported);
  DisplayEngineReport report;
  CHECK(engine.start(rig.setup(), &report) == S::Ok);
  // Another client or an unknown source.
  CHECK(!engine.handle_interrupt(0x0A, 0x09, 0).has_value());
  CHECK(!engine.handle_interrupt(kDisplayIhClient, 0xFE, 0).has_value());
  // HPD 1: decoded, acknowledged, the sense reported.
  rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 0);
  const Optional<AmdNavi4xDisplayEngine::Event> h = engine.handle_interrupt(kDisplayIhClient, route(AmdDisplayIrqKind::Hpd, 0),
                                                                            context(AmdDisplayIrqKind::Hpd, 0));
  CHECK(h.has_value() && h->irq.kind == AmdDisplayIrqKind::Hpd && h->irq.instance == 0 && h->connected);
  // HPD RX of pin 1.
  const Optional<AmdNavi4xDisplayEngine::Event> rx = engine.handle_interrupt(kDisplayIhClient, route(AmdDisplayIrqKind::HpdRx, 0),
                                                                             context(AmdDisplayIrqKind::HpdRx, 0));
  CHECK(rx.has_value() && rx->irq.kind == AmdDisplayIrqKind::HpdRx && rx->irq.instance == 0);
  // vblank of OTG 2 on, its VUPDATE decoded, off again; an OTG beyond the four refused.
  CHECK(engine.set_vblank(2, true) == S::Ok && rig.get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, 2) == 1);
  const Optional<AmdNavi4xDisplayEngine::Event> v = engine.handle_interrupt(kDisplayIhClient, route(AmdDisplayIrqKind::VUpdateNoLock, 2),
                                                                            context(AmdDisplayIrqKind::VUpdateNoLock, 2));
  CHECK(v.has_value() && v->irq.kind == AmdDisplayIrqKind::VUpdateNoLock && v->irq.instance == 2);
  CHECK(engine.set_vblank(4, true) == S::BadArgument);
  CHECK(engine.set_vblank(3, true) == S::Ok);
  CHECK(engine.set_vblank(2, false) == S::Ok && rig.get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, 2) == 0);
  // The outbox: three notifications (one an HPD notify) drained, the read pointer moved past them; a second interrupt finds none.
  rig.post_notifications(2, amd_display::kDmubOutDpAuxReply);
  rig.post_notifications(1, amd_display::kDmubOutDpHpdNotify);
  const Optional<AmdNavi4xDisplayEngine::Event> o = engine.handle_interrupt(kDisplayIhClient, 0x68, context(AmdDisplayIrqKind::DmcubOutbox1, 0));
  CHECK(o.has_value() && o->irq.kind == AmdDisplayIrqKind::DmcubOutbox1 && o->notifications == 3 && o->hpd_notifications == 1);
  CHECK(uint32_t(rig.mmio.peek(rig.at(R::DmcubOutboxRptr, 1))) == 3 * 64);
  const Optional<AmdNavi4xDisplayEngine::Event> none = engine.handle_interrupt(kDisplayIhClient, 0x68, context(AmdDisplayIrqKind::DmcubOutbox1, 0));
  CHECK(none.has_value() && none->notifications == 0);
  // More than one batch at once, across the ring's end.
  rig.post_notifications(126, amd_display::kDmubOutDpAuxReply);
  const Optional<AmdNavi4xDisplayEngine::Event> many = engine.handle_interrupt(kDisplayIhClient, 0x68, context(AmdDisplayIrqKind::DmcubOutbox1, 0));
  CHECK(many.has_value() && many->notifications == 126 && engine.outbox_notifications() == 129);
  // stop() turns the vblank still on (OTG 3) off too.
  engine.stop();
  CHECK(rig.quiet());
  CHECK(!engine.handle_interrupt(kDisplayIhClient, 0x68, 8).has_value());
}

void test_suspend_resume() {
  Rig rig;
  AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  DisplayEngineReport report;
  CHECK(engine.suspend() == S::NotSupported);
  CHECK(engine.resume(&report) == S::NotSupported && report.failed == DisplayStep::kNotRunning);
  CHECK(engine.start(rig.setup(), &report) == S::Ok);
  CHECK(engine.set_vblank(1, true) == S::Ok);
  CHECK(engine.resume(&report) == S::NotSupported);   // running
  CHECK(engine.suspend() == S::Ok && engine.suspended() && !engine.running() && rig.quiet());
  const size_t smu_before = rig.smu.seen.size();
  CHECK(engine.resume(&report) == S::Ok && engine.running() && !engine.suspended());
  // Section 7 again: the DMCUB booted, step 14 sent again, the pins armed again; the vblank is the client's to enable again.
  CHECK(rig.get(Fd::DmcubCntl_DmcubEnable) == 1 && rig.smu.seen.size() == smu_before + 3 && report.hpd_pins == 0x3);
  CHECK(rig.get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, 1) == 0);
  // A GPU reset took the DMCUB (SCRATCH0 0): the device suspends and resumes the engine the same way.
  CHECK(engine.suspend() == S::Ok);
  rig.mmio.poke(rig.at(R::DmcubScratch, 0), 0);
  CHECK(engine.resume(&report) == S::Ok && (report.dmub_boot_status & 0x3) == 0x3);
  // A resume that fails leaves nothing on, and a later one may succeed.
  CHECK(engine.suspend() == S::Ok);
  rig.dmub.boot = false;
  CHECK(engine.resume(&report) == S::Timeout && report.failed == DisplayStep::kDmub && rig.quiet() && !engine.running());
  rig.dmub.boot = true;
  CHECK(engine.resume(&report) == S::Ok && engine.running());
  engine.stop();
  CHECK(rig.quiet() && engine.resume(&report) == S::NotSupported);
}

// Interrupts and vblank changes on two threads while the device's thread suspends and resumes the engine 40 times: every entry is either
// ignored (the engine is down) or decoded; nothing is left enabled after the last stop.
void test_threads() {
  Rig rig;
  AmdNavi4xDisplayEngine engine(rig.mmio, rig.time, rig.identity, rig.vbios);
  DisplayEngineReport report;
  CHECK(engine.start(rig.setup(), &report) == S::Ok);
  std::atomic<bool> done{false};
  std::atomic<uint32_t> decoded{0}, bad{0};
  auto taker = [&] {
    while (!done.load()) {
      const Optional<AmdNavi4xDisplayEngine::Event> e = engine.handle_interrupt(kDisplayIhClient, route(AmdDisplayIrqKind::VUpdateNoLock, 1),
                                                                                context(AmdDisplayIrqKind::VUpdateNoLock, 1));
      if (e.has_value()) {
        decoded++;
        if (e->irq.kind != AmdDisplayIrqKind::VUpdateNoLock || e->irq.instance != 1) bad++;
      }
      (void)engine.handle_interrupt(kDisplayIhClient, 0x68, context(AmdDisplayIrqKind::DmcubOutbox1, 0));
    }
  };
  auto client = [&] {
    bool on = true;
    while (!done.load()) {
      const S s = engine.set_vblank(1, on);
      if (s != S::Ok && s != S::NotSupported) bad++;
      on = !on;
    }
  };
  std::thread a(taker), b(taker), c(client);
  for (int i = 0; i < 40; ++i) {
    if (engine.suspend() != S::Ok) bad++;
    if (engine.resume(&report) != S::Ok) bad++;
  }
  done.store(true);
  a.join();
  b.join();
  c.join();
  engine.stop();
  CHECK(bad.load() == 0 && decoded.load() > 0 && rig.quiet());
}

}  // namespace

int main() {
  test_identity();
  test_sources_and_watermarks();
  test_links();
  test_start();
  test_backdoor();
  test_firmware_display();
  test_failures();
  test_interrupts();
  test_suspend_resume();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi4xDisplayEngineTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xDisplayEngineTest: all passed\n");
  return 0;
}
