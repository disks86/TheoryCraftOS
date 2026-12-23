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

// The TV side of the Nv30 unit against docs/Hardware/Nvidia/NV30NV40.md section 12 and NV30NV40.TvEncoder.md: DAC load detection (analog
// and TV, the head switch, the restore), the NV42/NV43 TV sequence, the pin decode and the quirk path; the TV mode limits and lists; the
// flicker-filter model against an independent evaluation of the companion's real-number parameters; the PTV and CTV state of every
// standard; the head state; the encoder's save, load order, 0x3e pulse, commit, DPMS and resume; the external encoder's GPU side.
//
// Assumptions of the DAC model (written from section 12, not from the driver): a DAC's TEST_CONTROL reads bit 28 (and the TV pin bits
// 31:29) only while the DAC is powered (bit 16 clear), its DACCLK has bit 0 set, and the head named by DACCLK bit 8 has TEST_CONTROL bit
// 12 set and TESTPOINT_DATA bit 31 set; then a load is seen. For the NV42/NV43 sequence the pins appear when DACCLK's low byte is 0x21
// and 0x680c1c/0x680c14 hold 1 << 20 / 4 << 16: pin 0x4 (bit 30) while 0x680c6c holds the green level, pins 0x8 and 0x2 (bits 31 and
// 29) while it holds the red level. The PTV encoder registers are a 64-byte file behind the 0xd220 index and 0xd224 data ports.
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Tv.hpp"

using namespace hardware::nv_nv30;
namespace ev = hardware::nv_evo;
using W = drivertest::RegisterModel::Write;

namespace {

class FakeGpio final : public INv30GpioFunctions {
 public:
  std::map<uint8_t, bool> lines;
  std::vector<std::pair<uint8_t, bool>> history;
  Nv30Status set(uint8_t function, bool state) override {
    auto f = lines.find(function);
    if (f == lines.end()) return Nv30Status::Unsupported;
    f->second = state;
    history.push_back({function, state});
    return Nv30Status::Ok;
  }
  Nv30Status get(uint8_t function, bool* state) override {
    auto f = lines.find(function);
    if (f == lines.end()) return Nv30Status::Unsupported;
    *state = f->second;
    return Nv30Status::Ok;
  }
};

ev::NvEvoNv04Config display(uint8_t chipset, uint8_t heads = 2) {
  ev::NvEvoNv04Config c;
  c.chipset = chipset;
  c.heads = heads;
  c.gf4 = heads == 2;
  return c;
}

// The DAC comparator of section 12 on both DACs.
struct DacBoard {
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  bool load[2] = {false, false};      // a monitor on DAC 0 / DAC 1 (offset 0x68)
  uint8_t pins[2] = {0, 0};           // TV pins seen
  uint32_t green = 0, red = 0;        // NV42 levels the model answers to

  explicit DacBoard() {
    for (uint32_t d = 0; d < 2; ++d) {
      const uint32_t off = d * tvreg::kSecondDac;
      bar0.registers.define(tvreg::kTestControl + off).on_read([this, d, off](uint64_t v) { return sense(d, off, v); });
    }
  }
  uint32_t sense(uint32_t d, uint32_t off, uint64_t v) {
    uint32_t value = static_cast<uint32_t>(v) & 0x0fffffffu;
    const uint32_t dacclk = static_cast<uint32_t>(bar0.registers.peek(tvreg::kDacClk + off));
    const uint32_t head = (dacclk >> 8) & 1u;
    const uint32_t ht = static_cast<uint32_t>(bar0.registers.peek(tvreg::kTestControl + head * tvreg::kHeadStride));
    const uint32_t hp = static_cast<uint32_t>(bar0.registers.peek(tvreg::kTestPointData + head * tvreg::kHeadStride));
    const bool powered = (v & tvreg::kTestDacPowerDown) == 0;
    if (powered && (dacclk & 1u) && (ht & tvreg::kTestTpInsEn) && (hp & 0x80000000u)) {
      if (load[d]) value |= tvreg::kTestSenseAllHigh;
      value |= uint32_t{pins[d]} << 28;
    }
    // NV42/NV43 path.
    const uint32_t ho = head * tvreg::kHeadStride;
    if ((dacclk & 0xffu) == 0x21u && bar0.registers.peek(tvreg::kCtv + 0x1c + ho) == (1u << 20) &&
        bar0.registers.peek(tvreg::kCtv + 0x14 + ho) == (4u << 16)) {
      const uint64_t level = bar0.registers.peek(tvreg::kCtv + 0x6c + ho);
      if (level == green) value |= (uint32_t{pins[d]} << 28) & 0x40000000u;
      if (level == red) value |= (uint32_t{pins[d]} << 28) & 0xa0000000u;
    }
    return value;
  }
};

void dac_offsets() {
  uint32_t off = 7;
  CHECK(nv30_dac_offset(0x1, &off) == Nv30Status::Ok && off == 0);
  CHECK(nv30_dac_offset(0x4, &off) == Nv30Status::Ok && off == 0x68);
  CHECK(nv30_dac_offset(0x2, &off) == Nv30Status::BadArgument);
  CHECK(nv30_dac_offset(0x5, &off) == Nv30Status::BadArgument);
  CHECK(nv30_tv_connector_of_pins(0x2, false) == Nv30TvConnector::Composite);
  CHECK(nv30_tv_connector_of_pins(0x4, false) == Nv30TvConnector::Composite);
  CHECK(nv30_tv_connector_of_pins(0xc, false) == Nv30TvConnector::SVideo);
  CHECK(nv30_tv_connector_of_pins(0xe, false) == Nv30TvConnector::Scart);
  CHECK(nv30_tv_connector_of_pins(0xe, true) == Nv30TvConnector::Component);
  CHECK(nv30_tv_connector_of_pins(0x8, true) == Nv30TvConnector::Unknown);
  CHECK(nv30_tv_connector_of_pins(0x0, true) == Nv30TvConnector::Unknown);
  CHECK(nv30_tv_pin_mask(0xe0000000u) == 0xe && nv30_tv_pin_mask(0x10000000u) == 0);
}

void analog_load() {
  DacBoard b;
  const Nv30Chip chip = nv30test::chip(0x41);
  ev::NvEvoNv04Vga vga(b.bar0, b.time, display(0x41));
  FakeGpio gpio;
  gpio.lines[kNv30GpioTvDac0] = true;
  gpio.lines[kNv30GpioTvDac1] = false;
  Nv30DacLoad load(vga, chip, &gpio);
  // DAC 1 (OR C), on head 0 in DACCLK; head 0's syncs run (CR1A 7:6 clear), so head 1 takes the test.
  b.bar0.registers.poke(tvreg::kTestControl + 0x68, 0x00010000);   // powered down
  b.bar0.registers.poke(tvreg::kDacClk + 0x68, 0x001a0031);
  b.bar0.registers.poke(tvreg::kPowerCtrl2, 0xffffffff);
  b.bar0.registers.poke(tvreg::kPowerCtrl4, 0x000000ff);
  b.bar0.registers.poke(tvreg::kTestControl + 0x2000, 0x00000005);
  b.bar0.registers.poke(tvreg::kTestPointData + 0x2000, 0x12345678);
  b.bar0.set_cr(0, 0x1a, 0x00);
  b.load[1] = true;
  bool present = false;
  CHECK(load.detect_analog(0x68, 0, &present) == Nv30Status::Ok);
  CHECK(present);
  CHECK(b.bar0.registers.wrote_in_order({
      {tvreg::kTestControl + 0x68, 0x00000000},   // step 1: power-down bit cleared
      {tvreg::kPowerCtrl2, 0xd7ffffff},
      {tvreg::kPowerCtrl4, 0x000000cf},
      {tvreg::kDacClk + 0x68, 0x00000100},   // step 2: bits 0, 4, 5, 8 replaced; head 1; Curie: 0x1a << 16 cleared (VGA)
      {tvreg::kDacClk + 0x68, 0x00000101},
      {tvreg::kTestPointData + 0x2000, 0x80000000u | Nv30DacLoad::kVgaTestValue},
      {tvreg::kTestControl + 0x2000, 0x00001005},
      // step 5: restore in the document's order
      {tvreg::kTestControl + 0x2000, 0x00000005},
      {tvreg::kTestPointData + 0x2000, 0},
      {tvreg::kDacClk + 0x68, 0x001a0031},
      {tvreg::kTestControl + 0x68, 0x00010000},
      {tvreg::kPowerCtrl4, 0x000000ff},
      {tvreg::kPowerCtrl2, 0xffffffff},
  }));
  CHECK(b.bar0.registers.read_count(tvreg::kTestControl + 0x68) >= 3);   // the save and two samples
  CHECK(b.time.total_delay_us() == 4000 + 1000 + 5000);
  // The VGA probe drives the TV-DAC lines to 0, then gives them back.
  CHECK(gpio.lines[kNv30GpioTvDac0] && !gpio.lines[kNv30GpioTvDac1]);
  CHECK(gpio.history.size() == 4 && !gpio.history[0].second && !gpio.history[1].second);
  // The test point of head 1 was given back as zero (the document's restore), TEST_CONTROL of head 1 without bit 12.
  CHECK(b.bar0.registers.peek(tvreg::kTestPointData + 0x2000) == 0);
  CHECK(b.bar0.registers.peek(tvreg::kTestControl + 0x2000) == 5);

  // Head 0 with stopped syncs (CR1A 0xc0): head 0 is free and is used. No load. The VBIOS value replaces the default.
  b.bar0.registers.clear_log();
  b.bar0.set_cr(0, 0x1a, 0xc0);
  b.load[0] = false;
  b.bar0.registers.poke(tvreg::kDacClk, 0x00000000);
  CHECK(load.detect_analog(0, 0x00123456, &present) == Nv30Status::Ok);
  CHECK(!present);
  CHECK(b.bar0.registers.wrote_in_order({{tvreg::kDacClk, 0x00000000}, {tvreg::kDacClk, 0x00000001},
                                         {tvreg::kTestPointData, 0x80123456u}}));
  CHECK(b.bar0.registers.writes_to(tvreg::kPowerCtrl4).empty());   // only for the second DAC
  b.load[0] = true;
  CHECK(load.detect_analog(0, 0, &present) == Nv30Status::Ok && present);

  // A one-head view always uses head 0; a bad offset is refused; a dead chip is NoDevice.
  ev::NvEvoNv04Vga one(b.bar0, b.time, display(0x41, 1));
  Nv30DacLoad single(one, chip, nullptr);
  b.bar0.registers.poke(tvreg::kDacClk, 0x00000100);
  b.bar0.registers.clear_log();
  CHECK(single.detect_analog(0, 0, &present) == Nv30Status::Ok && present);
  CHECK(!b.bar0.registers.writes_to(tvreg::kTestPointData).empty());
  CHECK(b.bar0.registers.writes_to(tvreg::kTestPointData + 0x2000).empty());
  CHECK(single.detect_analog(0x10, 0, &present) == Nv30Status::BadArgument);
  b.bar0.set_dead(true);
  CHECK(single.detect_analog(0, 0, &present) == Nv30Status::NoDevice);
}

void tv_load() {
  // Generic sequence (NV41): TV-DAC lines at 1 during the sample, 0xa0 per channel, Curie 0x1a << 16 in DACCLK.
  DacBoard b;
  const Nv30Chip chip = nv30test::chip(0x41);
  ev::NvEvoNv04Vga vga(b.bar0, b.time, display(0x41));
  FakeGpio gpio;
  gpio.lines[kNv30GpioTvDac0] = false;
  gpio.lines[kNv30GpioTvDac1] = false;
  Nv30DacLoad load(vga, chip, &gpio);
  b.bar0.set_cr(0, 0x1a, 0xc0);
  b.pins[0] = 0xc;
  Nv30TvSense sense;
  CHECK(load.detect_tv(0, 0, false, 0, &sense) == Nv30Status::Ok);
  CHECK(sense.connector == Nv30TvConnector::SVideo && sense.pins == 0xc && sense.known);
  CHECK(b.bar0.registers.wrote_in_order({{tvreg::kDacClk, 0x001a0000}, {tvreg::kDacClk, 0x001a0001},
                                         {tvreg::kTestPointData, 0x80000000u | Nv30DacLoad::kTvTestValue}}));
  CHECK(gpio.history.size() == 4 && gpio.history[0].second && gpio.history[1].second);
  CHECK(!gpio.lines[kNv30GpioTvDac0] && !gpio.lines[kNv30GpioTvDac1]);
  b.pins[0] = 0xe;
  CHECK(load.detect_tv(0, 0, true, 0, &sense) == Nv30Status::Ok && sense.connector == Nv30TvConnector::Component);
  b.pins[0] = 0;
  CHECK(load.detect_tv(0, 0, true, 0, &sense) == Nv30Status::Ok && sense.connector == Nv30TvConnector::Unknown);
  // Rankine: no 0x1a << 16.
  DacBoard r;
  ev::NvEvoNv04Vga rv(r.bar0, r.time, display(0x31));
  Nv30DacLoad rl(rv, nv30test::chip(0x31), nullptr);
  r.bar0.set_cr(0, 0x1a, 0xc0);
  r.pins[0] = 0x4;
  CHECK(rl.detect_tv(0, 0, false, 0, &sense) == Nv30Status::Ok && sense.connector == Nv30TvConnector::Composite);
  CHECK(r.bar0.registers.wrote_in_order({{tvreg::kDacClk, 0x00000001}}));
  // A board quirk fixes the pins: nothing is touched, the state is unknown.
  r.bar0.registers.clear_log();
  CHECK(rl.detect_tv(0, 0, false, 0xc, &sense) == Nv30Status::Ok);
  CHECK(sense.connector == Nv30TvConnector::SVideo && !sense.known);
  CHECK(r.bar0.registers.accesses().empty());
  CHECK(rl.detect_tv(0x30, 0, false, 0, &sense) == Nv30Status::BadArgument);
  // A TV-DAC line that answers get but fails to drive: the sample is refused, the registers are still given back.
  struct FailingGpio final : public INv30GpioFunctions {
    Nv30Status set(uint8_t, bool) override { return Nv30Status::Timeout; }
    Nv30Status get(uint8_t, bool* s) override {
      *s = false;
      return Nv30Status::Ok;
    }
  } failing;
  DacBoard f;
  ev::NvEvoNv04Vga fv(f.bar0, f.time, display(0x41));
  Nv30DacLoad fl(fv, nv30test::chip(0x41), &failing);
  f.bar0.set_cr(0, 0x1a, 0xc0);
  f.bar0.registers.poke(tvreg::kDacClk, 0x00000130);
  f.load[0] = true;
  bool present = true;
  CHECK(fl.detect_analog(0, 0, &present) == Nv30Status::Timeout && present);
  CHECK(f.bar0.registers.peek(tvreg::kDacClk) == 0x00000130);
}

void nv42_tv_load() {
  for (uint8_t chipset : {0x42, 0x43}) {
    DacBoard b;
    const Nv30Chip chip = nv30test::chip(chipset);
    ev::NvEvoNv04Vga vga(b.bar0, b.time, display(chipset));
    FakeGpio gpio;
    gpio.lines[kNv30GpioTvDac0] = false;
    gpio.lines[kNv30GpioTvDac1] = false;
    Nv30DacLoad load(vga, chip, &gpio);
    // DAC 0 on head 1.
    b.bar0.registers.poke(tvreg::kDacClk, 0x00010155);
    b.bar0.registers.poke(tvreg::kTestControl, 0x00000777);
    const uint32_t ho = 0x2000;
    b.bar0.registers.poke(tvreg::kFpHoriz + 4 + ho, 11);
    b.bar0.registers.poke(tvreg::kFpHoriz + 12 + ho, 12);
    b.bar0.registers.poke(tvreg::kFpHoriz + 16 + ho, 13);
    b.bar0.registers.poke(tvreg::kFpTgControl + ho, 14);
    b.bar0.registers.poke(tvreg::kCtv + 0x1c + ho, 15);
    b.bar0.registers.poke(tvreg::kCtv + 0x14 + ho, 16);
    b.bar0.registers.poke(tvreg::kCtv + 0x6c + ho, 17);
    b.green = 0xeb;
    b.red = 0x82;
    b.pins[0] = 0xc;   // S-Video: luma (0x4) on the green level, chroma (0x8) on the red one
    Nv30TvSense sense;
    CHECK(load.detect_tv(0, 0, false, 0, &sense) == Nv30Status::Ok);
    CHECK(sense.connector == Nv30TvConnector::SVideo);
    CHECK(b.bar0.registers.wrote_in_order({
        {tvreg::kFpHoriz + 4 + ho, 1343}, {tvreg::kFpHoriz + 12 + ho, 1047}, {tvreg::kFpHoriz + 16 + ho, 1183},
        {tvreg::kFpTgControl + ho, 0x11100011}, {tvreg::kTestControl, 0},
        {tvreg::kDacClk, 0x00010122}, {tvreg::kDacClk, 0x00010121},
        {tvreg::kCtv + 0x1c + ho, 1u << 20}, {tvreg::kCtv + 0x14 + ho, 4u << 16},
        {tvreg::kCtv + 0x6c + ho, 0xeb}, {tvreg::kCtv + 0x6c + ho, 0x82},
        // restore, reverse order
        {tvreg::kCtv + 0x6c + ho, 17}, {tvreg::kCtv + 0x14 + ho, 16}, {tvreg::kCtv + 0x1c + ho, 15},
        {tvreg::kDacClk, 0x00010155}, {tvreg::kTestControl, 0x00000777}, {tvreg::kFpTgControl + ho, 14},
        {tvreg::kFpHoriz + 16 + ho, 13}, {tvreg::kFpHoriz + 12 + ho, 12}, {tvreg::kFpHoriz + 4 + ho, 11},
    }));
    CHECK(b.time.total_delay_us() == 1000 + 20000 + 20000);
    CHECK(gpio.history.size() == 4 && gpio.history[0].second);
    // Composite on the CVBS pin only (0x2): seen on the red level.
    b.pins[0] = 0x2;
    CHECK(load.detect_tv(0, 0, false, 0, &sense) == Nv30Status::Ok && sense.connector == Nv30TvConnector::Composite);
    // A VBIOS TV test value replaces the levels.
    b.green = 0x111;
    b.red = 0x222;
    b.pins[0] = 0x4;
    CHECK(load.detect_tv(0, 0x222u | 0x111u << 10, false, 0, &sense) == Nv30Status::Ok && sense.connector == Nv30TvConnector::Composite);
    b.bar0.set_dead(true);
    CHECK(load.detect_tv(0, 0, false, 0, &sense) == Nv30Status::NoDevice);
  }
}

void tv_modes() {
  // Every SD list entry is accepted on every SD standard at its own clock, and the clock gives the field rate.
  for (uint32_t s = 0; s < 8; ++s) {
    const auto standard = static_cast<Nv30TvStandard>(s);
    for (uint32_t i = 0; i < kNv30TvSdModes; ++i) {
      ev::NvEvoNv04Mode m;
      CHECK(nv30_tv_sd_mode(standard, i, &m) == Nv30Status::Ok);
      const bool ok = nv30_tv_check_mode(standard, m) == Nv30Status::Ok;
      CHECK(ok == (m.clock_khz <= 70000));
      CHECK(m.hdisplay == kNv30TvSdModeList[i].h[0] && m.double_scan == kNv30TvSdModeList[i].double_scan);
    }
  }
  ev::NvEvoNv04Mode m;
  CHECK(nv30_tv_sd_mode(Nv30TvStandard::Pal, 3, &m) == Nv30Status::Ok);
  CHECK(m.clock_khz == 23100 && m.hsync_negative && m.vsync_negative);
  CHECK(nv30_tv_sd_mode(Nv30TvStandard::Pal, 0, &m) == Nv30Status::Ok && m.clock_khz == 12320);   // 320x200 double scan
  CHECK(nv30_tv_sd_mode(Nv30TvStandard::Pal, 8, &m) == Nv30Status::BadArgument);
  CHECK(nv30_tv_sd_mode(Nv30TvStandard::Hd720p, 0, &m) == Nv30Status::BadArgument);
  // Refresh tolerance: 0.6 Hz.
  CHECK(nv30_tv_sd_mode(Nv30TvStandard::Pal, 3, &m) == Nv30Status::Ok);
  ev::NvEvoNv04Mode near = m;
  near.clock_khz = 23100 + 23100 * 590 / 50000;   // +0.59 Hz
  CHECK(nv30_tv_check_mode(Nv30TvStandard::Pal, near) == Nv30Status::Ok);
  near.clock_khz = 23100 + 23100 * 620 / 50000;
  CHECK(nv30_tv_check_mode(Nv30TvStandard::Pal, near) == Nv30Status::BadArgument);
  CHECK(nv30_tv_check_mode(Nv30TvStandard::NtscM, m) == Nv30Status::BadArgument);   // a 50 Hz mode
  ev::NvEvoNv04Mode inter = m;
  inter.interlaced = true;
  CHECK(nv30_tv_check_mode(Nv30TvStandard::Pal, inter) == Nv30Status::BadArgument);
  ev::NvEvoNv04Mode zero;
  CHECK(nv30_tv_check_mode(Nv30TvStandard::Pal, zero) == Nv30Status::BadArgument);
  // Component: the output mode itself, smaller sizes, nothing larger, the same interlace, no double scan, at most 400 MHz.
  for (uint32_t s = 8; s < kNv30TvStandards; ++s) {
    const auto standard = static_cast<Nv30TvStandard>(s);
    ev::NvEvoNv04Mode out;
    CHECK(nv30_tv_output_mode(standard, &out) == Nv30Status::Ok);
    CHECK(nv30_tv_check_mode(standard, out) == Nv30Status::Ok);
    ev::NvEvoNv04Mode big = out;
    big.hdisplay = static_cast<uint16_t>(out.hdisplay + 8);
    CHECK(nv30_tv_check_mode(standard, big) == Nv30Status::BadArgument);
    ev::NvEvoNv04Mode flip = out;
    flip.interlaced = !out.interlaced;
    CHECK(nv30_tv_check_mode(standard, flip) == Nv30Status::BadArgument);
    ev::NvEvoNv04Mode ds = out;
    ds.double_scan = true;
    CHECK(nv30_tv_check_mode(standard, ds) == Nv30Status::BadArgument);
    ev::NvEvoNv04Mode fast = out;
    fast.clock_khz = 400001;
    CHECK(nv30_tv_check_mode(standard, fast) == Nv30Status::BadArgument);
  }
  ev::NvEvoNv04Mode out;
  CHECK(nv30_tv_output_mode(Nv30TvStandard::Hd1080i, &out) == Nv30Status::Ok && out.interlaced && out.clock_khz == 74250);
  CHECK(nv30_tv_output_mode(Nv30TvStandard::Pal, &out) == Nv30Status::BadArgument);
  CHECK(nv30_tv_is_ctv(Nv30TvStandard::Hd480p) && !nv30_tv_is_ctv(Nv30TvStandard::Hd576i));
  CHECK(std::string(nv30_tv_standard_name(Nv30TvStandard::Hd720p)) == "hd720p");
}

// The companion's real-number parameters of two groups, evaluated in floating point: the register holds round(c) as an 8-bit two's
// complement number in bit 31 and bits 15:9.
struct RealGroup {
  uint32_t bank, group;
  double k[16];
};
constexpr RealGroup kReal[] = {
    {0, 0, {64.311690, -39.516924, 6.586143, 0.000002, 0.051285, 26.168746, -4.361449, -0.000001, 9.308169, 78.180965, -13.030158, -0.000001,
            -8.801540, -46.572890, 7.762145, -0.000000}},
    {0, 3, {51.787796, 21.211771, -18.993730, 1.853310, -41.470726, -17.775823, 13.057821, -1.15823, -154.235673, -44.878641, 40.656077,
            -3.695595, 112.201065, 39.992155, -25.155714, 2.113984}},
    {1, 2, {-14.780391, -16.042148, 2.673692, -0.000000, 39.541978, 5.680053, -0.946676, 0.000000, 152.994486, 12.625439, -2.119579,
            0.002708, -38.125089, -0.855880, 0.155359, -0.002245}},
};

void filters() {
  CHECK(nv30_tv_overscan_value(50) == 0xe1 && nv30_tv_overscan_value(0) == 0x100 && nv30_tv_overscan_value(100) == 0xc1);
  for (const RealGroup& g : kReal) {
    for (uint32_t mode : {320u, 640u, 720u, 800u, 1024u}) {
      for (uint8_t flicker : {0, 50, 100}) {
        for (uint8_t over : {0, 50, 100}) {
          const uint32_t native = g.bank == 0 ? 720 : 576;
          uint32_t bank[4][7];
          const uint32_t ov = nv30_tv_overscan_value(over);
          nv30_tv_filter_bank(g.bank, mode, native, ov, flicker, bank);
          double rs = double((uint64_t{mode} << 24) / (uint64_t{ov} * native)) / 65536.0;
          rs = rs < 1.0 ? 1.0 : rs;
          const double fl = double((int64_t{flicker} - 50) * ((int64_t{1} << 24) / 100)) / double(1 << 24);
          for (int i = 0; i < 7; ++i) {
            auto P = [&](int base) { return g.k[base] + g.k[base + 1] * i + g.k[base + 2] * i * i + g.k[base + 3] * i * i * i; };
            const double c = P(0) + P(4) * rs + P(8) * fl + P(12) * fl * rs;
            const uint32_t reg = bank[g.group][i];
            CHECK((reg & ~0x8000fe00u) == 0);
            const int32_t field = static_cast<int32_t>((reg >> 9) & 0x7f) - ((reg & 0x80000000u) != 0 ? 128 : 0);
            if (c > -127 && c < 127) CHECK(std::fabs(field - std::floor(c + 0.5)) <= 1.0);
          }
        }
      }
    }
  }
}

struct PtvBoard {
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  std::array<uint8_t, 64> encoder{};
  std::vector<std::pair<uint8_t, uint8_t>> encoder_writes;
  PtvBoard() {
    bar0.registers.define(tvreg::kPtvData)
        .on_write([this](uint64_t v) {
          const uint8_t i = static_cast<uint8_t>(bar0.registers.peek(tvreg::kPtvIndex) & 63u);
          encoder[i] = static_cast<uint8_t>(v);
          encoder_writes.push_back({i, static_cast<uint8_t>(v)});
        })
        .on_read([this](uint64_t) { return uint64_t{encoder[bar0.registers.peek(tvreg::kPtvIndex) & 63u]}; });
  }
};

Nv30TvRequest pal_request() {
  Nv30TvRequest r;
  r.standard = Nv30TvStandard::Pal;
  r.head = 1;
  r.connector = Nv30TvConnector::Composite;
  r.pins = 0x4;
  CHECK(nv30_tv_sd_mode(Nv30TvStandard::Pal, 5, &r.crtc) == Nv30Status::Ok);   // 720x576
  return r;
}

void sd_state() {
  Nv30TvState st;
  Nv30TvRequest r = pal_request();
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok);
  CHECK(!st.ctv && st.clock_khz == 90000 && st.head == 1);
  CHECK(st.ptv.d200 == 0x13111110);
  CHECK(st.ptv.d204 == 0x00010002);
  CHECK(st.ptv.d208 == 0xe140);
  CHECK(st.ptv.d20c == 0x808010 && st.ptv.d304 == 0x2d00000 && st.ptv.d500 == 0xe8e0 && st.ptv.d504 == 0x1710);
  CHECK(st.ptv.d508 == 0x1200000 && st.ptv.d600[4] == 0x1e00000 && st.ptv.d600[5] == 0x33);
  CHECK(st.ptv.d600[0] == 0 && st.ptv.d600[3] == 0);
  CHECK(st.fp_tg_control == tvreg::kFpTgDisabled);
  for (uint32_t i = 0; i < 64; ++i) {
    if (i == 0x07) CHECK(st.ptv.encoder[i] == 0x10);
    else if (i != 0x25) CHECK(st.ptv.encoder[i] == kNv30TvSd[0].image[i]);   // saturation 50 keeps 0x20/0x22
  }
  CHECK(st.ptv.encoder[0x25] == 0);
  for (const auto& g : st.ptv.hfilter2)
    for (uint32_t v : g) CHECK(v == 0);
  uint32_t bank[4][7];
  nv30_tv_filter_bank(0, 720, 720, 0xe1, 50, bank);
  CHECK(std::memcmp(bank, st.ptv.hfilter, sizeof bank) == 0);
  nv30_tv_filter_bank(1, 576, 576, 0xe1, 50, bank);
  CHECK(std::memcmp(bank, st.ptv.vfilter, sizeof bank) == 0);
  // Pins and connectors of 0xd204 and register 0x07.
  r.pins = 0x2;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok && st.ptv.d204 == 0x100002);
  r.pins = 0;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok && st.ptv.d204 == 0x110002);
  r.connector = Nv30TvConnector::SVideo;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok && st.ptv.d204 == 0x11012 && st.ptv.encoder[7] == 0x18);
  r.connector = Nv30TvConnector::Scart;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok && st.ptv.d204 == 0x111012 && st.ptv.encoder[7] == 0x18);
  r.connector = Nv30TvConnector::Component;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::BadArgument);   // PAL has no component output
  r.standard = Nv30TvStandard::Hd576i;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok && st.ptv.d204 == 0x111333 && st.ptv.encoder[7] == 0x14);
  // Saturation and hue.
  r = pal_request();
  r.saturation = 100;
  r.hue = 100;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok);
  CHECK(st.ptv.encoder[0x20] == 255 && st.ptv.encoder[0x22] == 255 && st.ptv.encoder[0x25] == 255);
  r.saturation = 0;
  r.hue = 40;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok);
  CHECK(st.ptv.encoder[0x20] == 0 && st.ptv.encoder[0x22] == 0 && st.ptv.encoder[0x25] == 102);
  // 480-line standards.
  Nv30TvRequest n;
  n.standard = Nv30TvStandard::NtscM;
  CHECK(nv30_tv_sd_mode(Nv30TvStandard::NtscM, 3, &n.crtc) == Nv30Status::Ok);
  CHECK(nv30_tv_compute(n, &st) == Nv30Status::Ok);
  CHECK(st.ptv.d508 == 0xf00000 && st.ptv.d600[5] == 0x13 && st.ptv.d200 == 0x13111100);
  // Refusals.
  n.overscan = 101;
  CHECK(nv30_tv_compute(n, &st) == Nv30Status::BadArgument);
  n.overscan = 50;
  n.head = 2;
  CHECK(nv30_tv_compute(n, &st) == Nv30Status::BadArgument);
  n.head = 0;
  n.dac_offset = 4;
  CHECK(nv30_tv_compute(n, &st) == Nv30Status::BadArgument);
  n.dac_offset = 0x68;
  n.crtc.clock_khz = 1;
  CHECK(nv30_tv_compute(n, &st) == Nv30Status::BadArgument);
}

void ctv_state() {
  Nv30TvRequest r;
  r.standard = Nv30TvStandard::Hd720p;
  r.head = 0;
  r.connector = Nv30TvConnector::Component;
  CHECK(nv30_tv_output_mode(Nv30TvStandard::Hd720p, &r.crtc) == Nv30Status::Ok);
  Nv30TvState st;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok);
  CHECK(st.ctv && st.clock_khz == 74250);
  CHECK(st.ctv_words[0] == kNv30TvHd[2].ctv[0] && st.ctv_words[37] == kNv30TvHd[2].ctv[37]);
  const uint32_t h[7] = {1279, 1649, 1296, 1348, 1356, 0, 1279};
  const uint32_t v[7] = {719, 749, 719, 724, 729, 0, 719};
  for (uint32_t i = 0; i < 7; ++i) CHECK(st.fp_horiz[i] == h[i] && st.fp_vert[i] == v[i]);
  CHECK(st.fp_tg_control == 0x11100011);
  CHECK(st.fp_debug0 == 0x01101191);
  CHECK(st.fp_debug1 == (0x10000000u | 0x800u << 16 | 0x1000u | 0x800u));
  CHECK(st.fp_debug2 == 0 && st.fp_margin_color == 0x801080);
  // A smaller CRTC mode is rescaled with the overscan margins.
  r.crtc.hdisplay = 1024;
  r.crtc.vdisplay = 576;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok);
  CHECK(st.fp_horiz[5] == 64 && st.fp_horiz[6] == 1215 && st.fp_vert[5] == 36 && st.fp_vert[6] == 683);
  CHECK(st.fp_debug1 == (0x10000000u | 1820u << 16 | 0x1000u | 1820u));
  r.overscan = 0;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok && st.fp_horiz[5] == 0 && st.fp_vert[5] == 0);
  r.overscan = 100;
  CHECK(nv30_tv_compute(r, &st) == Nv30Status::Ok && st.fp_horiz[5] == 128 && st.fp_vert[5] == 72);
  // hd1080i: overscan forced to 100; hd480p: CRTC = hdisplay + 2.
  Nv30TvRequest i;
  i.standard = Nv30TvStandard::Hd1080i;
  CHECK(nv30_tv_output_mode(Nv30TvStandard::Hd1080i, &i.crtc) == Nv30Status::Ok);
  i.crtc.hdisplay = 1280;
  i.crtc.vdisplay = 720;
  i.overscan = 0;
  CHECK(nv30_tv_compute(i, &st) == Nv30Status::Ok && st.fp_horiz[5] == 320 && st.fp_vert[5] == 180);
  CHECK(st.fp_horiz[2] == 1920 + 32);
  Nv30TvRequest p;
  p.standard = Nv30TvStandard::Hd480p;
  CHECK(nv30_tv_output_mode(Nv30TvStandard::Hd480p, &p.crtc) == Nv30Status::Ok);
  CHECK(nv30_tv_compute(p, &st) == Nv30Status::Ok && st.fp_horiz[2] == 722 && st.clock_khz == 27000);

  // Head state.
  ev::NvEvoNv04HeadState head;
  head.cr[0x33] = 0x40;
  nv30_tv_head_state(st, head);
  CHECK(head.cr[0x53] == 0x40 && head.cr[0x54] == 0 && head.r630 == 2 && head.tv_setup == 1 && head.r8c0 == 0);
  CHECK(head.cr[0x33] == (0x40 | 0x09));
  CHECK(head.fp_horiz[2] == 722 && head.fp_tg_control == st.fp_tg_control && head.fp_debug[1] == st.fp_debug1);
  CHECK(head.vpll_khz == 27000 && head.fp_margin_color == 0x801080);
  st.head = 1;
  ev::NvEvoNv04HeadState head1;
  nv30_tv_head_state(st, head1);
  CHECK(head1.cr[0x33] == 0x01);
  Nv30TvState sd;
  CHECK(nv30_tv_compute(pal_request(), &sd) == Nv30Status::Ok);
  ev::NvEvoNv04HeadState head2;
  nv30_tv_head_state(sd, head2);
  CHECK(head2.cr[0x33] == 0 && head2.vpll_khz == 90000 && head2.fp_tg_control == tvreg::kFpTgDisabled);

  // DACCLK.
  CHECK(nv30_tv_dacclk(nv30test::chip(0x44), 0x00000130, false, 0) == 0x001a0111);
  CHECK(nv30_tv_dacclk(nv30test::chip(0x44), 0x00000110, true, 0) == 0x001a0021);
  CHECK(nv30_tv_dacclk(nv30test::chip(0x44), 0x00000000, true, 1) == 0x001a0121);
  CHECK(nv30_tv_dacclk(nv30test::chip(0x35), 0x00000000, false, 1) == 0x00000011);
}

void encoder_registers() {
  PtvBoard b;
  const Nv30Chip chip = nv30test::chip(0x43);
  FakeGpio gpio;
  gpio.lines[kNv30GpioTvDac0] = false;
  gpio.lines[kNv30GpioTvDac1] = false;
  Nv30TvEncoder enc(b.bar0, chip, &gpio);
  CHECK(enc.restore() == Nv30Status::Unsupported);
  CHECK(enc.set_dpms(true, false) == Nv30Status::Unsupported);
  CHECK(enc.commit() == Nv30Status::Unsupported);
  CHECK(enc.resume() == Nv30Status::Unsupported);
  // The VBIOS state.
  for (uint32_t i = 0; i < 64; ++i) b.encoder[i] = static_cast<uint8_t>(0x80 + i);
  b.bar0.registers.poke(tvreg::kPtv200, 0x13111101);
  b.bar0.registers.poke(tvreg::kPtvHFilter2 + 0x5c + 24, 0xdeadbeef);
  CHECK(enc.save() == Nv30Status::Ok && enc.saved());

  Nv30TvState st;
  CHECK(nv30_tv_compute(pal_request(), &st) == Nv30Status::Ok);
  CHECK(enc.prepare(st) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(tvreg::kPtv200) == 0x13111100);
  CHECK(b.bar0.registers.peek(tvreg::kFpTgControl + 0x2000) == tvreg::kFpTgDisabled);
  CHECK(gpio.history.size() == 2 && !gpio.history[0].second);
  b.bar0.registers.poke(tvreg::kDacClk, 0x00000135);
  CHECK(enc.route_dac(st) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(tvreg::kDacClk) == 0x001a0115);
  b.bar0.registers.clear_log();
  b.encoder_writes.clear();
  CHECK(enc.load(st) == Nv30Status::Ok && enc.loaded());
  // The 64 encoder registers in index order, then the 0x3e pulse last.
  CHECK(b.encoder_writes.size() == 66);
  for (uint32_t i = 0; i < 64; ++i) CHECK(b.encoder_writes[i].first == i && b.encoder_writes[i].second == st.ptv.encoder[i]);
  CHECK(b.encoder_writes[64] == std::make_pair(uint8_t{0x3e}, uint8_t{1}));
  CHECK(b.encoder_writes[65] == std::make_pair(uint8_t{0x3e}, uint8_t{0}));
  // Banks at their group offsets, then the registers in step 6's order.
  CHECK(b.bar0.registers.writes_to(tvreg::kPtvHFilter + 0x40 + 8).back() == st.ptv.hfilter[2][2]);
  CHECK(b.bar0.registers.writes_to(tvreg::kPtvVFilter + 0x5c + 24).back() == st.ptv.vfilter[3][6]);
  CHECK(b.bar0.registers.writes_to(tvreg::kPtvHFilter2 + 0x5c + 24).back() == 0);
  CHECK(b.bar0.registers.wrote_in_order({{tvreg::kPtvHFilter + 0x5c + 24, st.ptv.hfilter[3][6]},
                                         {tvreg::kPtvHFilter2, 0},
                                         {tvreg::kPtvVFilter, st.ptv.vfilter[0][0]},
                                         {tvreg::kPtv200, 0x13111110},
                                         {tvreg::kPtv204, st.ptv.d204},
                                         {tvreg::kPtv208, 0xe140},
                                         {tvreg::kPtv20c, 0x808010},
                                         {tvreg::kPtv304, 0x2d00000},
                                         {tvreg::kPtv500, 0xe8e0},
                                         {tvreg::kPtv504, 0x1710},
                                         {tvreg::kPtv508, 0x1200000},
                                         {0xd600, 0}, {0xd604, 0}, {0xd608, 0}, {0xd60c, 0},
                                         {0xd610, 0x1e00000}, {0xd614, 0x33},
                                         {tvreg::kPtvIndex, 0x3e}}));
  // Commit: chipset 0x43 is below 0x44.
  b.bar0.registers.poke(tvreg::kDacClk, 0x001a0114);
  CHECK(enc.commit() == Nv30Status::Ok && enc.on());
  CHECK(b.bar0.registers.writes_to(tvreg::kTestControl).back() == 0xf0000000u);
  CHECK(b.bar0.registers.peek(tvreg::kPtv200) == 0x13111111);
  CHECK((b.bar0.registers.peek(tvreg::kDacClk) & 1) == 1);
  CHECK(gpio.lines[kNv30GpioTvDac0] && gpio.lines[kNv30GpioTvDac1]);
  // DPMS off with the DAC shared keeps DACCLK bit 0; alone clears it.
  CHECK(enc.set_dpms(false, true) == Nv30Status::Ok);
  CHECK(b.bar0.registers.peek(tvreg::kPtv200) == 0x13111110 && (b.bar0.registers.peek(tvreg::kDacClk) & 1) == 1);
  CHECK(!gpio.lines[kNv30GpioTvDac0]);
  CHECK(enc.set_dpms(false, false) == Nv30Status::Ok && (b.bar0.registers.peek(tvreg::kDacClk) & 1) == 0);
  // Resume while off: the state again, still off.
  b.encoder.fill(0);
  CHECK(enc.resume() == Nv30Status::Ok);
  CHECK(b.encoder[0x07] == 0x10 && b.bar0.registers.peek(tvreg::kPtv200) == 0x13111110);
  CHECK(enc.set_dpms(true, false) == Nv30Status::Ok);
  b.encoder.fill(0);
  CHECK(enc.resume() == Nv30Status::Ok && b.bar0.registers.peek(tvreg::kPtv200) == 0x13111111);
  // Restore at unload: the saved encoder file and the saved second bank.
  CHECK(enc.restore() == Nv30Status::Ok);
  CHECK(b.encoder[0x3f] == 0x80 + 0x3f && b.encoder[0x3e] == 0);   // the 0x3e pulse ends at 0
  CHECK(b.bar0.registers.peek(tvreg::kPtvHFilter2 + 0x5c + 24) == 0xdeadbeef);
  CHECK(b.bar0.registers.peek(tvreg::kPtv200) == 0x13111101);

  // CTV on head 1 of a 0x44: the 38 words of the head, TEST_CONTROL 0x00100000, FP generator by DPMS.
  PtvBoard c;
  const Nv30Chip c44 = nv30test::chip(0x44);
  Nv30TvEncoder ce(c.bar0, c44, nullptr);
  Nv30TvRequest r;
  r.standard = Nv30TvStandard::Hd576p;
  r.head = 1;
  r.dac_offset = 0x68;
  CHECK(nv30_tv_output_mode(Nv30TvStandard::Hd576p, &r.crtc) == Nv30Status::Ok);
  Nv30TvState cs;
  CHECK(nv30_tv_compute(r, &cs) == Nv30Status::Ok);
  CHECK(ce.route_dac(cs) == Nv30Status::Ok && c.bar0.registers.peek(tvreg::kDacClk + 0x68) == 0x001a0121);
  c.encoder_writes.clear();
  CHECK(ce.load(cs) == Nv30Status::Ok);
  CHECK(c.encoder_writes.empty());
  for (uint32_t i = 0; i < kNv30CtvWords; ++i) CHECK(c.bar0.registers.peek(0x682c00 + 4 * i) == kNv30TvHd[1].ctv[i]);
  CHECK(c.bar0.registers.writes_to(0x680c00).empty());
  c.bar0.registers.poke(tvreg::kPtv200, 0x13111111);
  CHECK(ce.commit() == Nv30Status::Ok);
  CHECK(c.bar0.registers.peek(tvreg::kTestControl + 0x68) == 0x00100000u);
  CHECK(c.bar0.registers.peek(tvreg::kFpTgControl + 0x2000) == cs.fp_tg_control);
  CHECK(c.bar0.registers.peek(tvreg::kPtv200) == 0x13111110);   // CTV: the PTV output stays off
  CHECK(ce.set_dpms(false, false) == Nv30Status::Ok);
  CHECK(c.bar0.registers.peek(tvreg::kFpTgControl + 0x2000) == tvreg::kFpTgDisabled);
  CHECK((c.bar0.registers.peek(tvreg::kDacClk + 0x68) & 1) == 0);
  Nv30TvState bad = cs;
  bad.head = 2;
  CHECK(ce.load(bad) == Nv30Status::BadArgument && ce.prepare(bad) == Nv30Status::BadArgument && ce.route_dac(bad) == Nv30Status::BadArgument);

  // A chip that fell off the bus.
  PtvBoard d;
  Nv30TvEncoder de(d.bar0, c44, nullptr);
  d.bar0.set_dead(true);
  CHECK(de.save() == Nv30Status::NoDevice && !de.saved());
  CHECK(de.prepare(cs) == Nv30Status::NoDevice);
  CHECK(de.route_dac(cs) == Nv30Status::NoDevice);
}

void external_head() {
  nv30test::Bar0Model bar0;
  drivertest::FakeDriverTime time;
  ev::NvEvoNv04Vga vga(bar0, time, display(0x35));
  Nv30ExternalTvHead ext(vga);
  bar0.set_cr(1, 0x33, 0xff);
  bar0.set_cr(0, 0x49, 0x13);
  bar0.set_cr(1, 0x49, 0x02);
  bar0.registers.poke(tvreg::kTvSetup + 0x2000, 7);
  CHECK(ext.bind(1, true) == Nv30Status::Ok);
  CHECK(bar0.registers.writes_to(tvreg::kFpTgControl + 0x2000).back() == tvreg::kFpTgDisabled);
  CHECK(time.total_delay_us() == 50000);
  CHECK(bar0.cr(1, 0x33) == (0xff & ~0x3b));
  CHECK(bar0.cr(0, 0x49) == 0x03 && bar0.cr(1, 0x49) == 0x12);
  CHECK(bar0.registers.peek(tvreg::kTvSetup + 0x2000) == 0);
  CHECK(ext.bind(0, false) == Nv30Status::Ok && time.total_delay_us() == 50000);
  CHECK(bar0.cr(0, 0x49) == 0x13 && bar0.cr(1, 0x49) == 0x02);
  CHECK(ext.bind(2, false) == Nv30Status::BadArgument);
  // TV clock selects.
  bar0.registers.poke(tvreg::kPllCoeffSelect, 0x10050700);
  bar0.set_cr(1, 0x1a, 0x04);
  CHECK(ext.set_clock_select(1, true) == Nv30Status::Ok);
  CHECK(bar0.registers.peek(tvreg::kPllCoeffSelect) == 0x100c0700 && bar0.cr(1, 0x1a) == 0x84);
  CHECK(ext.set_clock_select(0, true) == Nv30Status::Ok && bar0.registers.peek(tvreg::kPllCoeffSelect) == 0x10030700);
  CHECK(ext.set_clock_select(0, false) == Nv30Status::Ok && bar0.registers.peek(tvreg::kPllCoeffSelect) == 0x10000700);
  // Head state.
  ev::NvEvoNv04HeadState s;
  s.tv_setup = 5;
  Nv30ExternalTvHead::head_state(840, 625, s);
  const uint32_t tv[7] = {625, 1, 1, 840, 1, 1, 64};
  for (uint32_t i = 0; i < 7; ++i) CHECK(s.tv[i] == tv[i]);
  CHECK(s.tv_setup == 0 && (s.cr[0x49] & 0x10) == 0x10);
  bar0.set_dead(true);
  CHECK(ext.set_clock_select(0, true) == Nv30Status::NoDevice);
}

}  // namespace

int main() {
  dac_offsets();
  analog_load();
  tv_load();
  nv42_tv_load();
  tv_modes();
  filters();
  sd_state();
  ctv_state();
  encoder_registers();
  external_head();
  return nv30test::report("Nv30TvTest");
}
