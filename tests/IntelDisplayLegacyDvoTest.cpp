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

// DVO on i830 to i865 (DisplayLegacy.md section 12.13.3): the probe table and its conditions (bit-banging, DPLL_DVO_2X_MODE), each
// chip's registers for detect, mode set and power against the document's values, the port register, the encoder in the GMCH mode
// set, the firmware mode readback, and the failure paths (no chip, a chip that stops answering, a panel that never powers on).
//
// Run: tests/run_host_tests.sh IntelDisplayLegacyDvoTest

#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyDvo.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDvo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDvoTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static DisplayMode make_mode(uint16_t w, uint16_t h, uint32_t clock) {
  DisplayMode m;
  m.clock_khz = clock;
  m.hdisplay = w; m.hsync_start = static_cast<uint16_t>(w + 24); m.hsync_end = static_cast<uint16_t>(w + 160);
  m.htotal = static_cast<uint16_t>(w + 320);
  m.vdisplay = h; m.vsync_start = static_cast<uint16_t>(h + 3); m.vsync_end = static_cast<uint16_t>(h + 9);
  m.vtotal = static_cast<uint16_t>(h + 38);
  return m;
}

static DisplayMode mode_vga() {
  DisplayMode m;
  m.clock_khz = 25175;
  m.hdisplay = 640; m.hsync_start = 656; m.hsync_end = 752; m.htotal = 800;
  m.vdisplay = 480; m.vsync_start = 490; m.vsync_end = 492; m.vtotal = 525;
  return m;
}

using W = FakeDvoBus::Write;
static bool same(const std::vector<W>& got, const std::vector<W>& want) {
  if (got.size() != want.size()) return false;
  for (size_t i = 0; i < got.size(); ++i) {
    if (got[i].reg != want[i].reg || got[i].value != want[i].value) return false;
  }
  return true;
}

static void test_specs_and_port() {
  // The probe table in the document's order.
  const DvoChipKind kinds[kDvoDeviceSpecs] = {DvoChipKind::Sil164, DvoChipKind::Ch7xxx, DvoChipKind::Ch7xxx, DvoChipKind::Ivch,
                                              DvoChipKind::Tfp410, DvoChipKind::Ch7017, DvoChipKind::Ns2501};
  const uint8_t addresses[kDvoDeviceSpecs] = {0x38, 0x76, 0x75, 0x02, 0x38, 0x75, 0x38};
  const uint8_t ports[kDvoDeviceSpecs] = {2, 2, 2, 0, 2, 2, 1};
  for (uint32_t i = 0; i < kDvoDeviceSpecs; ++i) {
    const DvoDeviceSpec& s = dvo_device_spec(i);
    CHECK(s.kind == kinds[i] && s.address == addresses[i] && s.port == ports[i]);
    CHECK(s.pin == (s.kind == DvoChipKind::Ivch ? GmbusPin::Ssc : GmbusPin::DpB));
    const bool lvds = s.kind == DvoChipKind::Ivch || s.kind == DvoChipKind::Ch7017 || s.kind == DvoChipKind::Ns2501;
    CHECK(s.type == (lvds ? DvoType::Lvds : DvoType::Tmds));
  }
  CHECK(&dvo_device_spec(99) == &dvo_device_spec(0));
  CHECK(dvo_chip_name(DvoChipKind::Ns2501)[0] == 'N');

  // The mode-set value keeps bit 26, bits 25:24 and bit 6 and nothing else of the old value.
  namespace p = dvo::port;
  const uint32_t old = 0xFFFFFFFFu;
  const uint32_t v = dvo_port_value(old, 1, true, false);
  CHECK(v == (p::kDvoDedicatedIntEnable | p::kDvoPreserveMask | p::kDvoActDataOrderMask | p::kDvoDataOrderFp | p::kDvoBorderEnable |
              p::kDvoBlankActiveHigh | p::kDvoPipeSelMask | p::kDvoPipeStall | p::kDvoHsyncActiveHigh));
  CHECK(v == 0x570040CCu);
  CHECK(dvo_port_value(0, 0, false, true) == (0x4000u | 0x80u | 0x4u | 0x10000000u | 0x10u));
  CHECK((dvo_port_value(0, 0, false, false) & p::kDvoEnable) == 0);
  CHECK(dvo_srcdim_value(1024, 768) == ((1024u << 12) | 768u));
  CHECK(dvo_srcdim_value(0xFFFF, 0xFFFF) == 0x7FF7FFu);   // clipped to the 11-bit fields

  for (const Platform pl : {Platform::I830, Platform::I845G, Platform::I85x, Platform::I865G}) {
    Rig rig(pl);
    CHECK(dvo_port_present(rig.chip, 0) && dvo_port_present(rig.chip, 2) && !dvo_port_present(rig.chip, 3));
  }
  for (const Platform pl : {Platform::I915G, Platform::G45, Platform::Ironlake}) {
    Rig rig(pl, pl == Platform::Ironlake ? Pch::IbexPeak : Pch::None);
    CHECK(!dvo_port_present(rig.chip, 2));
  }
}

// --- Probing

struct ProbeRig {
  Rig rig{Platform::I830};
  FakeDvoBus dpb, ssc;
  IntelDisplayLegacyDvoDevices devices{rig.io, dpb, ssc};
  ProbeRig() {
    rig.mmio.poke(0x6014, 0x90000000u);   // pipe A DPLL running, no 2x mode
    rig.mmio.poke(0x6018, 0x00000000u);
  }
  bool two_x() const {
    return (rig.mmio.peek(0x6014) & reg::kDpllDvo2XMode) != 0 && (rig.mmio.peek(0x6018) & reg::kDpllDvo2XMode) != 0;
  }
};

static void add_sil164(FakeDvoBus& bus) { bus.chips[0x38] = {{0x00, 0x01}, {0x02, 0x06}}; }

static void test_probe() {
  {  // The NS2501 answers only with DPLL_DVO_2X_MODE on: probing sets it on every pipe and restores the DPLLs afterwards.
    ProbeRig r;
    r.dpb.chips[0x38] = {{0x00, 0x05}, {0x02, 0x26}};
    r.dpb.alive[0x38] = [&r] { return r.two_x(); };
    bool found = false;
    CHECK(r.devices.probe(&found) == DisplayStatus::Ok && found);
    CHECK(r.devices.spec() != nullptr && r.devices.spec()->kind == DvoChipKind::Ns2501 && r.devices.spec()->port == 1);
    CHECK(r.devices.chip() != nullptr && r.devices.chip()->kind() == DvoChipKind::Ns2501);
    CHECK(r.rig.mmio.peek(0x6014) == 0x90000000u && r.rig.mmio.peek(0x6018) == 0);
    // Every probe transfer bit-banged; GMBUS is back afterwards on both buses.
    CHECK(r.dpb.transfers > 0 && r.dpb.transfers_not_bit_banged == 0 && r.ssc.transfers_not_bit_banged == 0);
    CHECK(!r.dpb.bit_banging && !r.ssc.bit_banging);
    CHECK(r.dpb.bit_banging_calls == std::vector<bool>({true, false}) && r.ssc.bit_banging_calls == std::vector<bool>({true, false}));
  }
  {  // The first row that answers wins: SiI164 before CH7xxx.
    ProbeRig r;
    add_sil164(r.dpb);
    r.dpb.chips[0x76] = {{0x4A, 0x83}, {0x4B, 0x17}};
    bool found = false;
    CHECK(r.devices.probe(&found) == DisplayStatus::Ok && found && r.devices.chip()->kind() == DvoChipKind::Sil164);
  }
  {  // CH7xxx at 0x76 with each vendor ID; a wrong device ID is not the chip.
    for (const uint8_t vendor : {0x83, 0x05, 0x84, 0x85, 0x95}) {
      ProbeRig r;
      r.dpb.chips[0x76] = {{0x4A, vendor}, {0x4B, 0x17}};
      bool found = false;
      CHECK(r.devices.probe(&found) == DisplayStatus::Ok && found && r.devices.spec() == &dvo_device_spec(1));
    }
    ProbeRig r;
    r.dpb.chips[0x76] = {{0x4A, 0x83}, {0x4B, 0x16}};   // 0x16 only for the CH7010 (vendor 0x05)
    bool found = true;
    CHECK(r.devices.probe(&found) == DisplayStatus::Ok && !found && r.devices.chip() == nullptr);
  }
  {  // The CH7010 at its alternative address 0x75 reports device ID 0x16.
    ProbeRig r;
    r.dpb.chips[0x75] = {{0x4A, 0x05}, {0x4B, 0x16}};
    bool found = false;
    CHECK(r.devices.probe(&found) == DisplayStatus::Ok && found && r.devices.spec() == &dvo_device_spec(2));
  }
  {  // The IVCH on the SSC bus: VR00 must hold its address; its registers are saved at probe.
    ProbeRig r;
    r.ssc.vr_chips[0x02] = {{0x00, 0x0002}, {0x20, 1024}, {0x21, 768}};
    bool found = false;
    CHECK(r.devices.probe(&found) == DisplayStatus::Ok && found && r.devices.chip()->kind() == DvoChipKind::Ivch);
    CHECK(r.devices.spec()->port == 0 && r.devices.chip()->type() == DvoType::Lvds);
    ProbeRig bad;
    bad.ssc.vr_chips[0x02] = {{0x00, 0x0003}};
    CHECK(bad.devices.probe(&found) == DisplayStatus::Ok && !found);
  }
  {  // TFP410 at 0x38 (after SiI164 refused it).
    ProbeRig r;
    r.dpb.chips[0x38] = {{0x00, 0x4C}, {0x01, 0x01}, {0x02, 0x10}, {0x03, 0x04}};
    bool found = false;
    CHECK(r.devices.probe(&found) == DisplayStatus::Ok && found && r.devices.chip()->kind() == DvoChipKind::Tfp410);
  }
  {  // CH7017/18/19 at 0x75 by its device ID; the CH7010 row at the same address refuses it first.
    for (const uint8_t id : {0x1B, 0x1A, 0x19}) {
      ProbeRig r;
      r.dpb.chips[0x75] = {{0x4A, 0x00}, {0x4B, id}};
      bool found = false;
      CHECK(r.devices.probe(&found) == DisplayStatus::Ok && found && r.devices.chip()->kind() == DvoChipKind::Ch7017);
    }
  }
  {  // Nothing answers: Ok, nothing found, DPLLs restored.
    ProbeRig r;
    bool found = true;
    CHECK(r.devices.probe(&found) == DisplayStatus::Ok && !found && r.devices.chip() == nullptr && r.devices.spec() == nullptr);
    CHECK(r.rig.mmio.peek(0x6014) == 0x90000000u && r.dpb.transfers > 0);
  }
  {  // Single-pipe i845G: only pipe A's DPLL is touched.
    Rig rig(Platform::I845G);
    FakeDvoBus dpb, ssc;
    add_sil164(dpb);
    rig.mmio.poke(0x6018, 0x12345678u);
    IntelDisplayLegacyDvoDevices devices(rig.io, dpb, ssc);
    bool found = false;
    CHECK(devices.probe(&found) == DisplayStatus::Ok && found);
    CHECK(rig.mmio.writes_to(0x6018).empty() && rig.mmio.writes_to(0x6014).size() == 2);
  }
  {  // Not a DVO platform.
    Rig rig(Platform::I915G);
    FakeDvoBus dpb, ssc;
    add_sil164(dpb);
    IntelDisplayLegacyDvoDevices devices(rig.io, dpb, ssc);
    bool found = true;
    CHECK(devices.probe(&found) == DisplayStatus::WrongPlatform && !found && dpb.transfers == 0);
  }
}

// --- The chips

static void test_sil164() {
  FakeDvoBus bus;
  add_sil164(bus);
  DvoSil164 chip(bus, 0x38);
  CHECK(chip.probe() && chip.type() == DvoType::Tmds);
  bool connected = true;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && !connected);
  bus.chips[0x38][0x09] = 0x02;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && connected);
  CHECK(chip.mode_set(mode_vga()) == DisplayStatus::Ok);
  CHECK(same(bus.writes, {{0x38, 0x08, 0x30}, {0x38, 0x09, 0x08}, {0x38, 0x0C, 0x09}}));
  bus.clear_log();
  CHECK(chip.power(true) == DisplayStatus::Ok && chip.power(false) == DisplayStatus::Ok);
  CHECK(same(bus.writes, {{0x38, 0x08, 0x31}, {0x38, 0x08, 0x30}}));
  bus.fail_after = 1;   // the read succeeds, the write fails
  CHECK(chip.power(true) == DisplayStatus::LinkFailed);
  bus.fail_after = 0;
  CHECK(chip.detect(&connected) == DisplayStatus::LinkFailed && chip.mode_set(mode_vga()) == DisplayStatus::LinkFailed);
  CHECK(!chip.probe());
  FakeDvoBus other;
  other.chips[0x38] = {{0x00, 0x01}, {0x02, 0x07}};
  DvoSil164 not_it(other, 0x38);
  CHECK(!not_it.probe());
}

static void test_ch7xxx() {
  FakeDvoBus bus;
  bus.chips[0x76] = {{0x4A, 0x95}, {0x4B, 0x17}, {0x49, 0x01}, {0x1F, 0x19}};
  DvoCh7xxx chip(bus, 0x76);
  CHECK(chip.probe() && chip.vendor_id() == 0x95);
  // Detect: PM written with FPD clear and DVIL | DVIP set, CDET bit 5 read, PM restored.
  bool connected = true;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && !connected);
  CHECK(same(bus.writes, {{0x76, 0x49, 0xC0}, {0x76, 0x49, 0x01}}));
  bus.chips[0x76][0x20] = 0x20;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && connected);
  CHECK(chip.mode_valid(make_mode(1600, 1200, 162000)) && !chip.mode_valid(make_mode(1920, 1200, 193250)));
  // Up to 65 MHz: 23/08/16/60; IDF keeps its other bits, gains IBS, loses HSP/VSP, then HSP for positive hsync.
  bus.clear_log();
  DisplayMode m = make_mode(1024, 768, 65000);
  m.hsync_positive = true;
  CHECK(chip.mode_set(m) == DisplayStatus::Ok);
  CHECK(same(bus.writes, {{0x76, 0x31, 0x00}, {0x76, 0x32, 0x23}, {0x76, 0x33, 0x08}, {0x76, 0x34, 0x16}, {0x76, 0x35, 0x30},
                          {0x76, 0x36, 0x60}, {0x76, 0x37, 0x00}, {0x76, 0x1F, 0x89}, {0x76, 0x21, 0x08}, {0x76, 0x22, 0x16}}));
  // Above 65 MHz: 2D/06/26/A0; VSP for positive vsync.
  bus.clear_log();
  DisplayMode hi = make_mode(1280, 1024, 108000);
  hi.vsync_positive = true;
  CHECK(chip.mode_set(hi) == DisplayStatus::Ok);
  CHECK(bus.writes[1].value == 0x2D && bus.writes[2].value == 0x06 && bus.writes[3].value == 0x26 && bus.writes[5].value == 0xA0);
  CHECK(bus.writes[7].reg == 0x1F && bus.writes[7].value == 0x91);
  bus.clear_log();
  CHECK(chip.power(true) == DisplayStatus::Ok && chip.power(false) == DisplayStatus::Ok);
  CHECK(same(bus.writes, {{0x76, 0x49, 0xC0}, {0x76, 0x49, 0x01}}));
  // A chip that stops answering halfway through the mode set.
  bus.fail_after = 3;
  CHECK(chip.mode_set(m) == DisplayStatus::LinkFailed);
  bus.fail_after = 2;   // PM read and probe write succeed, the CDET read fails: PM is still restored if the bus allows
  CHECK(chip.detect(&connected) == DisplayStatus::LinkFailed);
}

static void test_tfp410() {
  FakeDvoBus bus;
  bus.chips[0x38] = {{0x00, 0x4C}, {0x01, 0x01}, {0x02, 0x10}, {0x03, 0x04}, {0x08, 0xBE}};
  DvoTfp410 chip(bus, 0x38);
  CHECK(chip.probe());
  bool connected = true;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && !connected);
  bus.chips[0x38][0x09] = 0x04;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && connected);
  CHECK(chip.mode_set(make_mode(1600, 1200, 162000)) == DisplayStatus::Ok && bus.writes.empty());   // follows its input
  CHECK(chip.power(true) == DisplayStatus::Ok && bus.chips[0x38][0x08] == 0xBF);
  CHECK(chip.power(false) == DisplayStatus::Ok && bus.chips[0x38][0x08] == 0xBE);
  FakeDvoBus wrong;
  wrong.chips[0x38] = {{0x00, 0x4C}, {0x01, 0x01}, {0x02, 0x10}, {0x03, 0x05}};
  DvoTfp410 not_it(wrong, 0x38);
  CHECK(!not_it.probe());
}

static void test_ivch() {
  namespace v = dvo::ivch;
  Rig rig(Platform::I85x, Pch::None, true);
  FakeDvoBus bus;
  auto& vr = bus.vr_chips[0x02];
  vr = {{0x00, 0x0002}, {0x20, 1024}, {0x21, 768}, {0x10, 0x0018}, {0x8E, 0x1234}};
  bool panel_stuck = false;
  bus.on_write = [&](uint8_t, uint8_t reg, uint16_t value) {
    if (reg == v::kVr01 && !panel_stuck) vr[v::kVr30] = (value & v::kVr01LcdEnable) ? v::kVr30PanelOn : 0;
  };
  DvoIvch chip(bus, 0x02, rig.time);
  CHECK(chip.reset() == DisplayStatus::WrongState);   // nothing saved yet
  CHECK(chip.probe() && chip.panel_width() == 1024 && chip.panel_height() == 768);
  bool connected = false;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && connected);
  CHECK(chip.mode_valid(make_mode(1024, 768, 65000)) && !chip.mode_valid(make_mode(1280, 1024, 113000)));

  // Reset: VR10 = 0, then the 24 saved registers in table order, VR10 (its saved value) last.
  vr[0x8E] = 0x9999;   // changed since the probe: reset puts the saved value back
  CHECK(chip.reset() == DisplayStatus::Ok);
  CHECK(bus.writes.size() == 25 && bus.writes[0].reg == 0x10 && bus.writes[0].value == 0);
  for (uint32_t i = 0; i < 24; ++i) CHECK(bus.writes[1 + i].reg == v::kBackupAddresses[i]);
  CHECK(bus.writes.back().reg == 0x10 && bus.writes.back().value == 0x0018 && vr[0x8E] == 0x1234);

  // The panel's own mode: no fitting; a dual-channel 18-bit panel (VR10 bits 3:2 = 2): dither.
  bus.clear_log();
  CHECK(chip.mode_set(make_mode(1024, 768, 65000)) == DisplayStatus::Ok);
  CHECK(bus.writes.size() == 27);
  CHECK(bus.writes[25].reg == v::kVr01 && bus.writes[25].value == v::kVr01DitherEnable);
  CHECK(bus.writes[26].reg == v::kVr40 && bus.writes[26].value == 0x3400);
  // A smaller mode: panel fit and clock gating, the ratios to VR42 then VR41, then VR01, VR40.
  bus.clear_log();
  CHECK(chip.mode_set(make_mode(800, 600, 40000)) == DisplayStatus::Ok);
  CHECK(bus.writes.size() == 29);
  CHECK(bus.writes[25].reg == v::kVr42 && bus.writes[25].value == ((799u << 16) / 1023u) >> 2);
  CHECK(bus.writes[26].reg == v::kVr41 && bus.writes[26].value == ((599u << 16) / 767u) >> 2);
  CHECK(bus.writes[27].reg == v::kVr01 && bus.writes[27].value == (v::kVr01DitherEnable | v::kVr01PanelFitEnable));
  CHECK(bus.writes[28].reg == v::kVr40 && bus.writes[28].value == 0x3500);
  // A 24-bit panel: no dither.
  vr[0x10] = 0x0014;
  CHECK(chip.probe());
  bus.clear_log();
  CHECK(chip.mode_set(make_mode(1024, 768, 65000)) == DisplayStatus::Ok && bus.writes[25].value == 0);
  // A larger mode scales down (ratio above 1.0 in the 2.14 field); one past four times the panel does not fit the 16-bit ratio.
  bus.clear_log();
  CHECK(chip.mode_set(make_mode(1280, 1024, 108000)) == DisplayStatus::Ok && bus.writes[25].value == ((1279u << 16) / 1023u) >> 2);
  CHECK(chip.mode_set(make_mode(4100, 768, 100000)) == DisplayStatus::InvalidArgument);
  CHECK(chip.mode_set(make_mode(0, 768, 65000)) == DisplayStatus::InvalidArgument);

  // Power on: reset, VR80 = 1, VR01 gains LCD and DVO enable, VR30 polled, then 16 ms.
  bus.clear_log();
  vr[v::kVr01] = 0x0010;
  uint64_t before = rig.time.total_delay_us();
  CHECK(chip.power(true) == DisplayStatus::Ok);
  CHECK(bus.writes[25].reg == v::kVr80 && bus.writes[25].value == 1);
  CHECK(bus.writes[26].reg == v::kVr01 && bus.writes[26].value == 0x0015);
  CHECK(rig.time.total_delay_us() - before == DvoIvch::kPowerSettleUs);
  // Power off: VR80 = 0, the enables cleared.
  bus.clear_log();
  CHECK(chip.power(false) == DisplayStatus::Ok);
  CHECK(bus.writes[25].value == 0 && bus.writes[26].reg == v::kVr01 && (bus.writes[26].value & 0x5) == 0);
  // A panel that never comes on: 100 polls 1 ms apart, then Timeout.
  panel_stuck = true;
  vr[v::kVr30] = 0;
  before = rig.time.total_delay_us();
  CHECK(chip.power(true) == DisplayStatus::Timeout);
  CHECK(rig.time.total_delay_us() - before == 100u * DvoIvch::kPanelPollUs + DvoIvch::kPowerSettleUs);
  // The chip stops answering.
  bus.fail_after = 5;
  CHECK(chip.power(true) == DisplayStatus::LinkFailed);
  bus.fail_after = 0;
  CHECK(!chip.probe());
  CHECK(chip.reset() == DisplayStatus::WrongState);   // a failed probe leaves nothing to restore
}

static void test_ch7017() {
  Rig rig(Platform::I85x, Pch::None, true);
  FakeDvoBus bus;
  bus.chips[0x75] = {{0x4B, 0x1B}, {0x63, 0x08}};
  DvoCh7017 chip(bus, 0x75, rig.time);
  CHECK(chip.probe());
  bool connected = false;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && connected);
  CHECK(chip.mode_valid(make_mode(1400, 1050, 108000)) && !chip.mode_valid(make_mode(1600, 1200, 162000)));
  // Below 100 MHz: power off first (0x49 = 0x3E, 0x63 bit 6 set), then the size and PLL registers in the document's order.
  const uint64_t before = rig.time.total_delay_us();
  CHECK(chip.mode_set(make_mode(1024, 768, 65000)) == DisplayStatus::Ok);
  CHECK(rig.time.total_delay_us() - before == DvoCh7017::kPowerSettleUs);
  CHECK(same(bus.writes, {{0x75, 0x49, 0x3E}, {0x75, 0x63, 0x48}, {0x75, 0x5F, 0x00}, {0x75, 0x62, 0x00}, {0x75, 0x61, 0x00},
                          {0x75, 0x60, 0x1C}, {0x75, 0x72, 0xA3}, {0x75, 0x71, 0xAD}, {0x75, 0x78, 0x20}, {0x75, 0x73, 0x08},
                          {0x75, 0x63, 0x0C}}));
  // 100 MHz and above: dual channel, charge pump high.
  bus.clear_log();
  CHECK(chip.mode_set(make_mode(1400, 1050, 108000)) == DisplayStatus::Ok);
  CHECK(same(bus.writes, {{0x75, 0x49, 0x3E}, {0x75, 0x63, 0x4C}, {0x75, 0x5F, 0x78}, {0x75, 0x62, 0x78}, {0x75, 0x61, 0x1A},
                          {0x75, 0x60, 0x25}, {0x75, 0x72, 0xAD}, {0x75, 0x71, 0xA3}, {0x75, 0x78, 0x60}, {0x75, 0x73, 0x1B},
                          {0x75, 0x63, 0x0D}}));
  // Power on clears bit 6 of 0x63 and keeps the rest.
  bus.clear_log();
  CHECK(chip.power(true) == DisplayStatus::Ok);
  CHECK(same(bus.writes, {{0x75, 0x49, 0x3E}, {0x75, 0x63, 0x0D}}));
  bus.fail_after = 4;
  CHECK(chip.mode_set(make_mode(1024, 768, 65000)) == DisplayStatus::LinkFailed);
  bus.fail_after = 0;
  CHECK(chip.power(true) == DisplayStatus::LinkFailed && !chip.probe());
  FakeDvoBus other;
  other.chips[0x75] = {{0x4B, 0x18}};
  DvoCh7017 not_it(other, 0x75, rig.time);
  CHECK(!not_it.probe());
}

static void test_ns2501() {
  namespace n = dvo::ns2501;
  Rig rig(Platform::I830, Pch::None, true);
  FakeDvoBus bus;
  bus.chips[0x38] = {{0x00, 0x05}, {0x02, 0x26}};
  DvoNs2501 chip(bus, 0x38, rig.time);
  CHECK(chip.probe());
  bool connected = false;
  CHECK(chip.detect(&connected) == DisplayStatus::Ok && connected);
  CHECK(chip.mode_valid(mode_vga()) && chip.mode_valid(make_mode(800, 600, 40000)) && chip.mode_valid(make_mode(1024, 768, 65000)));
  CHECK(chip.mode_valid(make_mode(1024, 768, 65100)));   // the PLL's rounding
  CHECK(!chip.mode_valid(make_mode(1024, 768, 75000)) && !chip.mode_valid(make_mode(1280, 1024, 108000)));
  CHECK(chip.power(true) == DisplayStatus::WrongState && bus.writes.empty());   // no mode values yet
  CHECK(chip.mode_set(make_mode(1280, 1024, 108000)) == DisplayStatus::InvalidArgument && bus.writes.empty());

  // 1024 x 768: 3 initial values, 61 mode-independent ones, then the 29 per-mode registers ending with 0xC0 = sync.
  CHECK(chip.mode_set(make_mode(1024, 768, 65000)) == DisplayStatus::Ok);
  CHECK(bus.writes.size() == 3 + 61 + 29);
  for (uint32_t i = 0; i < 3; ++i) CHECK(bus.writes[i].reg == n::kInitialWrites[i][0] && bus.writes[i].value == n::kInitialWrites[i][1]);
  for (uint32_t i = 0; i < 61; ++i) {
    CHECK(bus.writes[3 + i].reg == n::kModeAgnosticWrites[i][0] && bus.writes[3 + i].value == n::kModeAgnosticWrites[i][1]);
  }
  const n::Mode& m = n::kModes[2];
  auto& regs = bus.chips[0x38];
  CHECK(regs[0x08] == m.conf && regs[0x1B] == m.pll_a && regs[0x1C] == (m.pll_b & 0xFF) && regs[0x1D] == (m.pll_b >> 8));
  CHECK(regs[0xC1] == (m.hstart & 0xFF) && regs[0xC2] == (m.hstart >> 8) && regs[0xC7] == (m.vstop & 0xFF) && regs[0xC8] == (m.vstop >> 8));
  CHECK(regs[0x80] == (m.vsync & 0xFF) && regs[0x81] == (m.vsync >> 8) && regs[0x82] == (m.vtotal & 0xFF) && regs[0x83] == (m.vtotal >> 8));
  CHECK(regs[0x98] == m.hpos && regs[0x8E] == m.vpos && regs[0x9C] == m.voffs && regs[0xB8] == (m.hscale & 0xFF) && regs[0xB9] == (m.hscale >> 8));
  CHECK(regs[0x10] == (m.vscale & 0xFF) && regs[0x11] == (m.vscale >> 8) && regs[0xF9] == m.dither && regs[0x41] == m.syncb);
  CHECK(bus.writes.back().reg == 0xC0 && bus.writes.back().value == m.sync);

  // Power on: C0 = sync | 8, 41 = syncb, 34 = 1, 15 ms, 8 = conf | BPAS, (conf again: BPAS clear in conf), 200 ms, 34 = 3, C0 = sync.
  bus.clear_log();
  uint64_t before = rig.time.total_delay_us();
  CHECK(chip.power(true) == DisplayStatus::Ok);
  CHECK(same(bus.writes, {{0x38, 0xC0, 0x0D}, {0x38, 0x41, 0x32}, {0x38, 0x34, 0x01}, {0x38, 0x08, 0x35}, {0x38, 0x08, 0x31},
                          {0x38, 0x34, 0x03}, {0x38, 0xC0, 0x05}}));
  CHECK(rig.time.total_delay_us() - before == DvoNs2501::kOutputSettleUs + DvoNs2501::kBacklightSettleUs);
  // Power off: 34 = 1, 200 ms, 8 = 0x34, 15 ms, 34 = 0.
  bus.clear_log();
  before = rig.time.total_delay_us();
  CHECK(chip.power(false) == DisplayStatus::Ok);
  CHECK(same(bus.writes, {{0x38, 0x34, 0x01}, {0x38, 0x08, 0x34}, {0x38, 0x34, 0x00}}));
  CHECK(rig.time.total_delay_us() - before == DvoNs2501::kOutputSettleUs + DvoNs2501::kBacklightSettleUs);
  // 640 x 480 (the PLL-rounded 25.170 MHz too).
  bus.clear_log();
  DisplayMode vga = mode_vga();
  vga.clock_khz = 25170;
  CHECK(chip.mode_set(vga) == DisplayStatus::Ok && regs[0x1B] == n::kModes[0].pll_a && bus.writes.back().value == n::kModes[0].sync);
  bus.fail_after = 70;
  CHECK(chip.mode_set(make_mode(800, 600, 40000)) == DisplayStatus::LinkFailed);
  bus.fail_after = 2;
  CHECK(chip.power(true) == DisplayStatus::LinkFailed);
  bus.fail_after = 0;
  CHECK(chip.power(false) == DisplayStatus::LinkFailed && !chip.probe());
}

// --- The port and the encoder

struct EncoderRig {
  Rig rig;
  FakeDvoBus bus;
  DvoSil164 chip{bus, 0x38};
  explicit EncoderRig(Platform p = Platform::I830) : rig(p) { add_sil164(bus); }
};

static EncoderContext context(const DisplayMode& mode, uint8_t pipe) {
  EncoderContext c;
  c.pipe = pipe;
  c.transcoder = pipe;
  c.mode = mode;
  c.port_clock_khz = mode.clock_khz;
  return c;
}

static void test_encoder() {
  {
    EncoderRig e;
    IntelDisplayLegacyDvoEncoder enc(e.rig.io, 2, e.chip);
    CHECK(enc.outputs() == kOutputDvoC && enc.pll_output() == PllOutput::Dvo);
    e.rig.mmio.poke(0x61160, 0x07000040u | 0x00008000u | 0x00000F00u);   // preserve bits plus VGA sync and tristates to drop
    DisplayMode m = make_mode(1024, 768, 65000);
    m.vsync_positive = true;
    const EncoderContext ctx = context(m, 1);
    CHECK(enc.pre_enable(ctx) == DisplayStatus::Ok);
    // DVO_SRCDIM then DVO, the enable bit still clear.
    const auto log = e.rig.mmio.writes();
    CHECK(e.rig.mmio.peek(0x61164) == ((1024u << 12) | 768u));
    CHECK(e.rig.mmio.peek(0x61160) == (0x07000040u | 0x4000u | 0x80u | 0x4u | 0x40000000u | 0x10000000u | 0x10u));
    CHECK(e.rig.mmio.writes_to(0x61164).size() == 1 && e.rig.mmio.writes_to(0x61160).size() == 1);
    bool srcdim_first = false;
    for (const auto& w : log) {
      if (w.offset == 0x61164) { srcdim_first = true; break; }
      if (w.offset == 0x61160) break;
    }
    CHECK(srcdim_first);
    // Enable: chip mode set, then the enable bit, then chip power on.
    CHECK(enc.enable(ctx) == DisplayStatus::Ok);
    CHECK((e.rig.mmio.peek(0x61160) & 0x80000000u) != 0);
    CHECK(same(e.bus.writes, {{0x38, 0x08, 0x30}, {0x38, 0x09, 0x08}, {0x38, 0x0C, 0x09}, {0x38, 0x08, 0x31}}));
    // Pre-enable refuses a port that is already on.
    CHECK(enc.pre_enable(ctx) == DisplayStatus::WrongState);
    // Disable: chip off first, then the enable bit cleared.
    e.bus.clear_log();
    CHECK(enc.disable(ctx) == DisplayStatus::Ok && enc.post_disable(ctx) == DisplayStatus::Ok);
    CHECK((e.rig.mmio.peek(0x61160) & 0x80000000u) == 0 && same(e.bus.writes, {{0x38, 0x08, 0x30}}));
    // A chip that fails at power on leaves the port off.
    e.bus.fail_after = 4;
    CHECK(enc.enable(ctx) == DisplayStatus::LinkFailed && (e.rig.mmio.peek(0x61160) & 0x80000000u) == 0);
    // A chip that fails at power off still gets the port turned off.
    e.bus.fail_after = 0xFFFFFFFFu;
    CHECK(enc.enable(ctx) == DisplayStatus::Ok);
    e.bus.fail_after = 0;
    CHECK(enc.disable(ctx) == DisplayStatus::LinkFailed && (e.rig.mmio.peek(0x61160) & 0x80000000u) == 0);
    // A chip mode set that fails leaves the port off.
    CHECK(enc.enable(ctx) == DisplayStatus::LinkFailed && (e.rig.mmio.peek(0x61160) & 0x80000000u) == 0);
  }
  {  // A mode the chip refuses, a pipe the platform lacks, the wrong platform.
    EncoderRig e;
    FakeDvoBus bus;
    bus.chips[0x76] = {{0x4A, 0x83}, {0x4B, 0x17}};
    DvoCh7xxx ch(bus, 0x76);
    IntelDisplayLegacyDvoEncoder enc(e.rig.io, 2, ch);
    CHECK(enc.pre_enable(context(make_mode(1920, 1200, 193250), 0)) == DisplayStatus::InvalidArgument);
    CHECK(enc.pre_enable(context(mode_vga(), 2)) == DisplayStatus::InvalidArgument);
    CHECK(e.rig.mmio.writes_to(0x61160).empty());
    EncoderRig single(Platform::I845G);
    IntelDisplayLegacyDvoEncoder one_pipe(single.rig.io, 1, single.chip);
    CHECK(one_pipe.outputs() == kOutputDvoB && one_pipe.pre_enable(context(mode_vga(), 1)) == DisplayStatus::InvalidArgument);
    EncoderRig gen3(Platform::I915G);
    IntelDisplayLegacyDvoEncoder none(gen3.rig.io, 2, gen3.chip);
    CHECK(none.pre_enable(context(mode_vga(), 0)) == DisplayStatus::WrongPlatform);
    CHECK(none.enable(context(mode_vga(), 0)) == DisplayStatus::WrongPlatform);
    CHECK(none.disable(context(mode_vga(), 0)) == DisplayStatus::WrongPlatform);
  }
}

static void model_gmch_pipes(Rig& rig) {
  for (uint32_t pipe = 0; pipe < 2; ++pipe) {
    const uint64_t conf = 0x70008 + 0x1000 * pipe;
    rig.mmio.define(0x70000 + 0x1000 * pipe).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? (v + 7) % 806 : v;
    });
    rig.mmio.define(0x70040 + 0x1000 * pipe).on_read([&rig, conf](uint64_t v) -> uint64_t {
      return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v;
    });
  }
}

// The encoder in the GMCH mode set of section 12.1 on i830: the DVO PLL table with DPLL_DVO_2X_MODE, the port on the pipe, the readout
// finding a DVO output, and the LVDS chips' fixed mode read back from the pipe the firmware drives through the port.
static void test_gmch_mode_set() {
  EncoderRig e;
  model_gmch_pipes(e.rig);
  IntelDisplayLegacyDvoEncoder enc(e.rig.io, 2, e.chip);
  const DisplayMode mode = make_mode(1024, 768, 65000);
  GmchPipeRequest r;
  r.pipe = 1;
  r.mode = mode;
  PipePlanCheck why = PipePlanCheck::Ok;
  const Optional<GmchPipePlan> plan = plan_gmch_pipe(e.rig.chip, r, enc, &why);
  CHECK(plan.has_value());
  if (!plan) {
    printf("  plan refused: %s\n", pipe_plan_check_name(why));
    return;
  }
  IntelDisplayLegacyGmchModeSet ms(e.rig.io, {});
  CHECK(ms.enable_pipe(*plan, enc) == DisplayStatus::Ok);
  const uint32_t port = static_cast<uint32_t>(e.rig.mmio.peek(0x61160));
  CHECK((port & reg::kDvoEnable) != 0 && (port & reg::kDvoPipeSelMask) != 0);
  CHECK((e.rig.mmio.peek(0x6018) & reg::kDpllDvo2XMode) != 0);
  CHECK(e.bus.chips[0x38][0x08] == 0x31);   // the chip powered on
  ReadoutClocks clocks;
  PipeReadout readout;
  CHECK(read_pipe(e.rig.io, 1, clocks, &readout) == DisplayStatus::Ok && (readout.outputs & kOutputDvoC) != 0);
  const Optional<DisplayMode> fw = dvo_firmware_mode(e.rig.io, 2, clocks);
  CHECK(fw.has_value() && fw->hdisplay == 1024 && fw->vdisplay == 768 && fw->htotal == mode.htotal && fw->vtotal == mode.vtotal);
  CHECK(!dvo_firmware_mode(e.rig.io, 1, clocks).has_value());   // port B is off
  CHECK(!dvo_firmware_mode(e.rig.io, 5, clocks).has_value());
  CHECK(ms.disable_pipe(1) == DisplayStatus::Ok);
  CHECK((e.rig.mmio.peek(0x61160) & reg::kDvoEnable) == 0 && e.bus.chips[0x38][0x08] == 0x30);
  CHECK(!dvo_firmware_mode(e.rig.io, 2, clocks).has_value());
}

int main() {
  test_specs_and_port();
  test_probe();
  test_sil164();
  test_ch7xxx();
  test_tfp410();
  test_ivch();
  test_ch7017();
  test_ns2501();
  test_encoder();
  test_gmch_mode_set();
  if (g_failed) {
    printf("IntelDisplayLegacyDvoTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDvoTest: all passed\n");
  return 0;
}
