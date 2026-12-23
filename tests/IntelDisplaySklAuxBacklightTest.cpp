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

// Backlight over DPCD and DSI DCS (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.5): the interface choice, the source OUI
// (read first, write only if different, then the refresh wait), the Intel HDR interface (probe rules, luminance override, level
// bytes, control bits per mode and version, MaxCLL/MaxFALL), the VESA interface (8/16-bit DPCD brightness, luminance control,
// enable over AUX or the pin), the DCS backlight (level width, control bits, CABC ports, versions with and without reads), and every
// failed transfer.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAuxBacklight.hpp"

using namespace hardware::intel_display_skl;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

struct FakeAux final : hardware::IDpcdAux {
  uint8_t dpcd[0x800] = {};
  uint32_t fail_read_at = 0xFFFFFFFFu, fail_write_at = 0xFFFFFFFFu;
  uint32_t writes = 0;
  uint32_t last_write = 0;
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (address == fail_read_at || address + out.size() > sizeof(dpcd)) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (address == fail_write_at || address + data.size() > sizeof(dpcd)) return false;
    for (uint64_t i = 0; i < data.size(); ++i) dpcd[address + i] = data[i];
    ++writes;
    last_write = address;
    return true;
  }
};

struct DcsCall {
  uint8_t port;
  uint8_t bytes[4];
  uint32_t size;
  bool hs;
};

struct FakeDcs final : IDsiDcs {
  DcsCall calls[32] = {};
  uint32_t count = 0, reads = 0;
  bool answer_reads = false, fail = false;
  uint8_t control = 0x01;
  bool dcs_write(uint8_t port, ConstByteView payload, bool high_speed) override {
    if (fail || count >= 32 || payload.size() > 4) return false;
    DcsCall& c = calls[count++];
    c.port = port;
    c.size = uint32_t(payload.size());
    for (uint32_t i = 0; i < c.size; ++i) c.bytes[i] = payload[i];
    c.hs = high_speed;
    return true;
  }
  bool dcs_read(uint8_t, uint8_t command, ByteView out) override {
    ++reads;
    if (!answer_reads || command != dcs::kGetControlDisplay || out.size() != 1) return false;
    out[0] = control;
    return true;
  }
};

void test_choice() {
  AuxBacklightChoice c = aux_backlight_choice(VbtBacklightControl::VesaEdpAux, 3);
  CHECK(c.try_vesa && !c.try_intel);
  c = aux_backlight_choice(VbtBacklightControl::DisplayDdi, 5);
  CHECK(!c.try_vesa && c.try_intel);
  c = aux_backlight_choice(VbtBacklightControl::DisplayDdi, 6);
  CHECK(c.try_vesa && !c.try_intel);
  c = aux_backlight_choice(VbtBacklightControl::Pmic, 3);
  CHECK(!c.try_vesa && !c.try_intel);
  c = aux_backlight_choice(VbtBacklightControl::DsiDcs, 7);
  CHECK(c.try_vesa && !c.try_intel);
  for (int s = 0; s <= int(AuxBacklightStatus::DcsFailed); ++s) CHECK(aux_backlight_status_name(AuxBacklightStatus(s))[0] != '?');
}

void test_source_oui() {
  FakeAux aux;
  drivertest::FakeDriverTime time;
  bool written = false;
  const uint64_t start = time.now_us();
  CHECK(aux_write_source_oui(aux, time, 30, &written) == AuxBacklightStatus::Ok && written);
  CHECK(aux.dpcd[0x300] == 0x00 && aux.dpcd[0x301] == 0xAA && aux.dpcd[0x302] == 0x01 && time.now_us() - start >= 30000);
  // Already there: no write, no wait.
  const uint32_t writes = aux.writes;
  const uint64_t t1 = time.now_us();
  CHECK(aux_write_source_oui(aux, time, 30, &written) == AuxBacklightStatus::Ok && !written && aux.writes == writes);
  CHECK(time.now_us() == t1);
  aux.dpcd[0x301] = 0;
  aux.fail_write_at = 0x300;
  CHECK(aux_write_source_oui(aux, time, 30, &written) == AuxBacklightStatus::AuxFailed && !written);
  aux.fail_read_at = 0x300;
  CHECK(aux_write_source_oui(aux, time, 30, nullptr) == AuxBacklightStatus::AuxFailed);
}

void test_intel_hdr() {
  FakeAux aux;
  IntelDisplaySklIntelHdrBacklight hdr(aux, 12);
  bool pwm = true;
  // Not probed.
  CHECK(hdr.set_level(10) == AuxBacklightStatus::NotSetUp && hdr.setup(0, 100) == AuxBacklightStatus::NotSetUp);
  CHECK(hdr.enable(IntelHdrState{}, 10, &pwm) == AuxBacklightStatus::NotSetUp && !pwm);
  CHECK(hdr.disable(&pwm) == AuxBacklightStatus::NotSetUp && !pwm);
  // Probe rules: CAP0 >= 1, CAP1 bit 4, EDID HDR type 1.
  aux.dpcd[0x340] = 1;
  aux.dpcd[0x341] = 0x0F;
  CHECK(hdr.probe(true) == AuxBacklightStatus::NotSupported);
  aux.dpcd[0x341] = 0xDF;   // everything but optimisation's neighbour... all caps incl. nits
  CHECK(hdr.probe(false) == AuxBacklightStatus::NotSupported);
  aux.dpcd[0x340] = 0;
  CHECK(hdr.probe(true) == AuxBacklightStatus::NotSupported);
  aux.dpcd[0x340] = 2;
  CHECK(hdr.probe(true) == AuxBacklightStatus::Ok && hdr.caps().usable && !hdr.caps().sdr_uses_aux);
  // Luminance override, default range when the EDID gives none.
  CHECK(hdr.setup(5, 600) == AuxBacklightStatus::Ok && aux.dpcd[0x34A] == 5 && aux.dpcd[0x34B] == 0 && aux.dpcd[0x34C] == 0x58 &&
        aux.dpcd[0x34D] == 2 && hdr.max_nits() == 600);
  CHECK(hdr.setup(0, 0) == AuxBacklightStatus::Ok && aux.dpcd[0x34C] == 0 && aux.dpcd[0x34D] == 2 && hdr.min_nits() == 0);
  CHECK(hdr.set_level(300) == AuxBacklightStatus::Ok && aux.dpcd[0x354] == 0x2C && aux.dpcd[0x355] == 1 && aux.dpcd[0x356] == 0 &&
        aux.dpcd[0x357] == 0);
  CHECK(hdr.set_level(513) == AuxBacklightStatus::BadLevel);
  // SDR on the PWM: control keeps bit 5 and unknown bit 6, clears the managed bits, no level write.
  aux.dpcd[0x344] = 0x7F;
  aux.dpcd[0x354] = 0;
  CHECK(hdr.enable(IntelHdrState{}, 200, &pwm) == AuxBacklightStatus::Ok && pwm);
  CHECK(aux.dpcd[0x344] == 0x60 && aux.dpcd[0x354] == 0);
  CHECK(hdr.disable(&pwm) == AuxBacklightStatus::Ok && pwm);
  // HDR on version 12 with a gamut SDP port: every bit the caps allow.
  IntelHdrState state;
  state.hdr = true;
  state.port_sends_gamut_sdp = true;
  state.max_cll = 1000;
  state.max_fall = 400;
  aux.dpcd[0x344] = 0;
  CHECK(hdr.enable(state, 200, &pwm) == AuxBacklightStatus::Ok && !pwm);
  CHECK(aux.dpcd[0x344] == 0x9F && aux.dpcd[0x346] == 0xE8 && aux.dpcd[0x347] == 3 && aux.dpcd[0x348] == 0x90 &&
        aux.dpcd[0x349] == 1 && aux.dpcd[0x354] == 200);
  CHECK(hdr.disable(&pwm) == AuxBacklightStatus::Ok && !pwm);
  // The value is unchanged: no control write.
  aux.writes = 0;
  aux.last_write = 0;
  CHECK(hdr.enable(state, 100, &pwm) == AuxBacklightStatus::Ok && aux.writes == 2 && aux.last_write == 0x354);
  // Version 10: no tone mapping. SDR over AUX when CAP2 bit 0.
  IntelHdrCaps caps = hdr.caps();
  CHECK(intel_hdr_ctrl_value(caps, 10, state, 0) == 0x9B);
  caps.sdr_uses_aux = true;
  CHECK(intel_hdr_ctrl_value(caps, 12, IntelHdrState{}, 0) == 0x10);
  IntelHdrState no_sdp = state;
  no_sdp.port_sends_gamut_sdp = false;
  CHECK(intel_hdr_ctrl_value(caps, 12, no_sdp, 0x20) == 0x3F);
  // Failures.
  aux.fail_read_at = 0x344;
  CHECK(hdr.enable(state, 10, &pwm) == AuxBacklightStatus::AuxFailed);
  aux.fail_read_at = 0xFFFFFFFFu;
  aux.fail_write_at = 0x346;
  CHECK(hdr.enable(state, 10, &pwm) == AuxBacklightStatus::AuxFailed);
  aux.fail_write_at = 0x354;
  CHECK(hdr.enable(state, 10, &pwm) == AuxBacklightStatus::AuxFailed && hdr.set_level(1) == AuxBacklightStatus::AuxFailed);
  CHECK(hdr.enable(state, 1000, &pwm) == AuxBacklightStatus::BadLevel);
  aux.fail_write_at = 0x34A;
  CHECK(hdr.setup(0, 100) == AuxBacklightStatus::AuxFailed);
  aux.fail_write_at = 0x344;
  aux.dpcd[0x344] = 0;
  CHECK(hdr.enable(state, 10, &pwm) == AuxBacklightStatus::AuxFailed);
  aux.fail_read_at = 0x340;
  CHECK(hdr.probe(true) == AuxBacklightStatus::AuxFailed && !hdr.caps().usable && hdr.set_level(1) == AuxBacklightStatus::NotSetUp);
}

void test_vesa() {
  {
    // 16-bit DPCD brightness, enable over AUX.
    FakeAux aux;
    aux.dpcd[0x700] = 3;
    aux.dpcd[0x701] = edp::kCap1TconAdjust | edp::kCap1AuxEnable;
    aux.dpcd[0x702] = edp::kBlCapAuxSet | edp::kBlCapByteCount;
    aux.dpcd[0x721] = 0x41;   // preset mode plus another bit
    IntelDisplaySklVesaBacklight vesa(aux);
    bool pwm = true;
    CHECK(vesa.enable(1, &pwm) == AuxBacklightStatus::NotSetUp);
    CHECK(vesa.probe(0) == AuxBacklightStatus::Ok && vesa.caps().max_level == 0xFFFF && vesa.caps().aux_enable);
    CHECK(vesa.enable(0x1234, &pwm) == AuxBacklightStatus::Ok && !pwm);
    CHECK(aux.dpcd[0x721] == 0x42 && aux.dpcd[0x722] == 0x12 && aux.dpcd[0x723] == 0x34 && aux.dpcd[0x720] == 1);
    CHECK(vesa.set_level(0x10000) == AuxBacklightStatus::BadLevel);
    CHECK(vesa.disable(&pwm) == AuxBacklightStatus::Ok && !pwm && aux.dpcd[0x720] == 0);
    // Disabled already: no write.
    const uint32_t writes = aux.writes;
    CHECK(vesa.disable(&pwm) == AuxBacklightStatus::Ok && aux.writes == writes);
    aux.fail_read_at = 0x720;
    CHECK(vesa.disable(&pwm) == AuxBacklightStatus::AuxFailed && vesa.enable(1, &pwm) == AuxBacklightStatus::AuxFailed);
    aux.fail_read_at = 0x721;
    CHECK(vesa.enable(1, &pwm) == AuxBacklightStatus::AuxFailed);
    aux.fail_read_at = 0xFFFFFFFFu;
    aux.fail_write_at = 0x722;
    CHECK(vesa.enable(1, &pwm) == AuxBacklightStatus::AuxFailed);
    aux.fail_write_at = 0x720;
    CHECK(vesa.enable(1, &pwm) == AuxBacklightStatus::AuxFailed);
    aux.dpcd[0x720] = 1;
    CHECK(vesa.disable(&pwm) == AuxBacklightStatus::AuxFailed);
    aux.fail_write_at = 0x721;
    aux.dpcd[0x721] = 0;
    CHECK(vesa.enable(1, &pwm) == AuxBacklightStatus::AuxFailed);
  }
  {
    // 8-bit brightness, enable on the pin: the PWM runs at full duty.
    FakeAux aux;
    aux.dpcd[0x701] = edp::kCap1TconAdjust | edp::kCap1PinEnable;
    aux.dpcd[0x702] = edp::kBlCapAuxSet;
    IntelDisplaySklVesaBacklight vesa(aux);
    bool pwm = false;
    CHECK(vesa.probe(0) == AuxBacklightStatus::Ok && vesa.caps().max_level == 0xFF);
    CHECK(vesa.enable(0x80, &pwm) == AuxBacklightStatus::Ok && pwm && aux.dpcd[0x722] == 0x80 && aux.dpcd[0x723] == 0);
    CHECK(aux.dpcd[0x720] == 0 && aux.dpcd[0x721] == 2);
    CHECK(vesa.set_level(0x100) == AuxBacklightStatus::BadLevel);
    CHECK(vesa.disable(&pwm) == AuxBacklightStatus::Ok && pwm);
  }
  {
    // eDP 1.5 luminance control: millinits, 24 bits little endian.
    FakeAux aux;
    aux.dpcd[0x700] = 6;
    aux.dpcd[0x701] = edp::kCap1TconAdjust | edp::kCap1AuxEnable;
    aux.dpcd[0x703] = edp::kCap2LuminanceControl;
    IntelDisplaySklVesaBacklight vesa(aux);
    bool pwm = true;
    CHECK(vesa.probe(400) == AuxBacklightStatus::Ok && vesa.caps().luminance && vesa.caps().max_level == 400);
    CHECK(vesa.enable(300, &pwm) == AuxBacklightStatus::Ok && !pwm && aux.dpcd[0x721] == 0x80);
    CHECK(aux.dpcd[0x734] == 0xE0 && aux.dpcd[0x735] == 0x93 && aux.dpcd[0x736] == 0x04);
    CHECK(vesa.set_level(401) == AuxBacklightStatus::BadLevel);
    aux.fail_write_at = 0x734;
    CHECK(vesa.set_level(1) == AuxBacklightStatus::AuxFailed);
    CHECK(vesa.probe(0) == AuxBacklightStatus::Ok && vesa.caps().max_level == 512);
    // Luminance bit below eDP 1.5 does not count.
    aux.dpcd[0x700] = 5;
    CHECK(vesa.probe(0) == AuxBacklightStatus::NotSupported && vesa.set_level(1) == AuxBacklightStatus::NotSetUp);
  }
  {
    FakeAux aux;
    aux.dpcd[0x701] = edp::kCap1AuxEnable;
    aux.dpcd[0x702] = edp::kBlCapAuxSet;
    IntelDisplaySklVesaBacklight vesa(aux);
    CHECK(vesa.probe(0) == AuxBacklightStatus::NotSupported);   // no TCON adjustment
    aux.dpcd[0x701] = edp::kCap1TconAdjust;
    aux.dpcd[0x702] = edp::kBlCapPwmPin;
    CHECK(vesa.probe(0) == AuxBacklightStatus::NotSupported);   // brightness on the pin only
    aux.fail_read_at = 0x700;
    CHECK(vesa.probe(0) == AuxBacklightStatus::AuxFailed);
    bool pwm = true;
    CHECK(vesa.disable(&pwm) == AuxBacklightStatus::NotSetUp && !pwm);
  }
}

void test_dcs() {
  {
    // Version 11, 8-bit, ports 0 and 1, CABC on port 1.
    FakeDcs dsi;
    dsi.answer_reads = true;
    IntelDisplaySklDcsBacklight bl(dsi, 11, 8, 0x3, 0x2);
    CHECK(bl.max_level() == 255);
    CHECK(bl.enable(128) == AuxBacklightStatus::Ok);
    CHECK(dsi.reads == 0 && dsi.count == 5);
    CHECK(dsi.calls[0].port == 0 && dsi.calls[0].size == 2 && dsi.calls[0].bytes[0] == 0x53 && dsi.calls[0].bytes[1] == 0x2C);
    CHECK(dsi.calls[1].port == 1 && dsi.calls[1].bytes[1] == 0x2C);
    CHECK(dsi.calls[2].port == 1 && dsi.calls[2].bytes[0] == 0x55 && dsi.calls[2].bytes[1] == 2);
    CHECK(dsi.calls[3].bytes[0] == 0x51 && dsi.calls[3].bytes[1] == 128 && dsi.calls[3].size == 2 && dsi.calls[3].hs);
    CHECK(dsi.calls[4].port == 1);
    CHECK(bl.set_level(256) == AuxBacklightStatus::BadLevel && bl.enable(300) == AuxBacklightStatus::BadLevel);
    dsi.count = 0;
    CHECK(bl.disable() == AuxBacklightStatus::Ok && dsi.count == 5);
    CHECK(dsi.calls[0].bytes[1] == 0 && dsi.calls[2].bytes[0] == 0x55 && dsi.calls[2].bytes[1] == 0);
    CHECK(dsi.calls[3].bytes[0] == 0x53 && dsi.calls[3].bytes[1] == 0 && dsi.calls[4].port == 1);
    dsi.fail = true;
    CHECK(bl.set_level(1) == AuxBacklightStatus::DcsFailed && bl.enable(1) == AuxBacklightStatus::DcsFailed &&
          bl.disable() == AuxBacklightStatus::DcsFailed);
  }
  {
    // Broxton (version 9): the control value read first; a 12-bit level in two big-endian bytes.
    FakeDcs dsi;
    dsi.answer_reads = true;
    dsi.control = 0x41;
    IntelDisplaySklDcsBacklight bl(dsi, 9, 12, 0x1, 0x0);
    CHECK(bl.max_level() == 4095);
    CHECK(bl.enable(0xABC) == AuxBacklightStatus::Ok && dsi.reads == 1 && dsi.count == 2);
    CHECK(dsi.calls[0].bytes[1] == 0x6D && dsi.calls[1].size == 3 && dsi.calls[1].bytes[1] == 0x0A && dsi.calls[1].bytes[2] == 0xBC);
    dsi.count = 0;
    dsi.control = 0x6D;
    CHECK(bl.disable() == AuxBacklightStatus::Ok && dsi.count == 2 && dsi.calls[1].bytes[1] == 0x41);
    // No answer: taken as 0.
    dsi.answer_reads = false;
    dsi.count = 0;
    CHECK(bl.enable(1) == AuxBacklightStatus::Ok && dsi.calls[0].bytes[1] == 0x2C);
    IntelDisplaySklDcsBacklight wide(dsi, 9, 24, 0x1, 0);
    CHECK(wide.max_level() == 0xFFFF);
    IntelDisplaySklDcsBacklight none(dsi, 12, 8, 0, 0);
    dsi.count = 0;
    CHECK(none.enable(10) == AuxBacklightStatus::Ok && dsi.count == 0);
  }
}

}  // namespace

int main() {
  test_choice();
  test_source_oui();
  test_intel_hdr();
  test_vesa();
  test_dcs();
  if (g_failed) {
    printf("IntelDisplaySklAuxBacklightTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklAuxBacklightTest: all passed\n");
  return 0;
}
