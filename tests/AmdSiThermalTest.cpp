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

// Host test of the fan and thermal controller of the discrete parts (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 4.11 and 5.11):
//   - the fan inputs from a PPLib fan table (formats 1 and 3, no fan, pulses, no table, a cut table);
//   - the fan table worked out by hand, its 36 bytes on both generations, 20000 random inputs against a reference written here, every
//     refusal;
//   - the start on GFX6 (MMIO registers, the SMC halted around the upload) and GFX7 (SMC registers, StartFanControl with its parameter,
//     fuzzy control), every message and argument in order, every field written with the bits outside it kept, the fan table read back
//     from SMC RAM, the stop;
//   - SMC fan control turned off for a missing table address, duty100 0 and an unbuildable table; each SMC message refused in turn;
//   - the range clamp, manual control in percent and RPM, the modes, the refusals, APUs refused, several threads at once.
#include <stdio.h>
#include <atomic>
#include <set>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdSiCiTables.hpp"
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiThermal.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Message numbers of the Smc companion, written out again.
constexpr uint32_t kMsgHalt = 0x10, kMsgResume = 0x11, kMsgEnableThermal6 = 0x16, kMsgFlush = 0x80, kMsgStartFan = 0x5B, kMsgStopFan = 0x5C;
constexpr uint32_t kMsgThermalEnable7 = 0x10A, kMsgThermalDisable7 = 0x133, kMsgSetFanPwmMax = 0x19A;

// Register addresses of the 4.11 table.
struct Regs {
  uint32_t thermal_ctrl, thermal_status, thermal_int, mult_thermal_ctrl, fdo0, fdo1, fdo2, tach_ctrl, tach_status;
};
constexpr Regs kRegs6{0x700, 0x704, 0x708, 0x710, 0x754, 0x758, 0x75C, 0x770, 0x774};
constexpr Regs kRegs7{0xC0300004, 0xC0300008, 0xC030000C, 0xC0300010, 0xC0300064, 0xC0300068, 0xC030006C, 0xC0300070, 0xC0300074};

constexpr uint32_t kSmcReset = 0x80000000, kSmcClock = 0x80000004, kSmcPc = 0x80000370, kRcu = 0xC0000004;
constexpr uint32_t kFanTable6 = 0x1F000, kFanTable7 = 0x21800;

void put_be(Bytes& b, uint32_t at, uint32_t v) {
  b[at] = static_cast<uint8_t>(v >> 24);
  b[at + 1] = static_cast<uint8_t>(v >> 16);
  b[at + 2] = static_cast<uint8_t>(v >> 8);
  b[at + 3] = static_cast<uint8_t>(v);
}

// One discrete board: the fake, the SMC loaded and running, the fan table address in the firmware header (0: none), and an SMC whose
// answer to a message is 0xFF for the messages in `fail`.
struct Board {
  Gen gen;
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access;
  AmdSiSmc smc;
  AmdSiFirmwareImage image{allocator};
  AmdSiThermal thermal;
  Regs regs;
  std::set<uint32_t> fail;
  Bytes file;

  explicit Board(Gen g, uint32_t fan_table, bool hook = true)
      : gen(g),
        gpu(g),
        access(gpu.bar, g == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time),
        smc(access, g == Gen::Gfx6 ? Chip::Tahiti : Chip::Bonaire),
        thermal(access, smc, g == Gen::Gfx6 ? Chip::Tahiti : Chip::Bonaire),
        regs(g == Gen::Gfx6 ? kRegs6 : kRegs7) {
    const Chip chip = g == Gen::Gfx6 ? Chip::Tahiti : Chip::Bonaire;
    file.assign(g == Gen::Gfx6 ? 0xF458 : 0x1FDEC, 0);
    for (uint32_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 5 + 3);
    put_be(file, g == Gen::Gfx6 ? 0x14 : 0x38, fan_table);
    if (image.parse(chip, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) != FirmwareError::None) {
      printf("image refused\n");
      ++g_failed;
    }
    if (g == Gen::Gfx7) gpu.smc_poke(kRcu, 1u << 7);
    if (smc.load(image) != SmcStatus::Ok) {
      printf("load refused\n");
      ++g_failed;
    }
    gpu.smc_poke(kSmcReset, 0);
    gpu.smc_poke(kSmcClock, 0);
    if (g == Gen::Gfx7) gpu.smc_poke(kSmcPc, 0x20100);
    if (hook) {
      const uint64_t response = g == Gen::Gfx6 ? 0x230 : 0x254;
      gpu.bar.define(response).on_read([this](uint64_t current) -> uint64_t {
        if (gpu.messages.empty()) return current;
        return fail.count(gpu.messages.back()) ? 0xFF : 1;
      });
    }
    // Values the start must keep outside its fields.
    poke(regs.thermal_int, 0x03000000u | 0xC00000FFu);
    poke(regs.thermal_ctrl, 0xFFC03FFFu);
    poke(regs.fdo1, 0xAB00 | 255);
    poke(regs.fdo2, (0x2u << 11) | 0x40 | 0x00F00000);   // default mode 2, TMIN 0x40
    poke(regs.tach_ctrl, 0xF0);
    poke(regs.mult_thermal_ctrl, 3u << 20);
  }
  void poke(uint32_t reg, uint32_t v) {
    if (gen == Gen::Gfx6) gpu.bar.poke(reg, v); else gpu.smc_poke(reg, v);
  }
  uint32_t peek(uint32_t reg) { return gen == Gen::Gfx6 ? static_cast<uint32_t>(gpu.bar.peek(reg)) : gpu.smc_peek(reg); }
  Bytes table_bytes(uint32_t at) {
    Bytes b;
    for (uint32_t i = 0; i < kFanTableBytes; i += 4) {
      const uint32_t w = gpu.smc_peek(at + i);
      for (int k = 3; k >= 0; --k) b.push_back(static_cast<uint8_t>(w >> (8 * k)));
    }
    return b;
  }
};

FanParameters sample_fan() {
  FanParameters f;
  f.ucode_fan_control = true;
  f.pulses_per_revolution = 2;
  f.t_hyst = 5;
  f.t_min = 4500;
  f.t_med = 6500;
  f.t_high = 8500;
  f.t_max = 10900;
  f.pwm_min = 2000;
  f.pwm_med = 5000;
  f.pwm_high = 8000;
  f.pwm_max = 9000;
  return f;
}

uint16_t be16(const Bytes& b, uint32_t at) { return static_cast<uint16_t>((b[at] << 8) | b[at + 1]); }
uint32_t be32(const Bytes& b, uint32_t at) { return (uint32_t{be16(b, at)} << 16) | be16(b, at + 2); }

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_fan_table_by_hand() {
  FanTable t;
  CHECK(compute_fan_table(sample_fan(), 255, 2700, 3, &t) == ThermalStatus::Ok);
  CHECK_EQ(t.fdo_mode, 0);
  CHECK_EQ(t.fdo_min, 51);               // 2000 * 255 / 10000
  CHECK_EQ(t.slope1, 61);                // (50 + 16 * 255 * 3000 / 2000) / 100
  CHECK_EQ(t.slope2, 61);
  CHECK_EQ(t.temp_min, 45);
  CHECK_EQ(t.temp_med, 65);
  CHECK_EQ(t.temp_max, 109);
  CHECK_EQ(t.hys_down, 5);
  CHECK_EQ(t.hys_up, 1);
  CHECK_EQ(t.hys_slope, 1);
  CHECK_EQ(t.temp_resp_lim, 5);
  CHECK_EQ(t.refresh_period, 168750);    // 100000 * 2700 / 1600
  CHECK_EQ(t.fdo_max, 255);
  CHECK_EQ(t.temp_src, 3);
  // Refusals leave the output alone.
  FanTable keep;
  keep.fdo_max = 77;
  FanParameters f = sample_fan();
  CHECK(compute_fan_table(f, 0, 2700, 3, &keep) == ThermalStatus::BadFanTable);
  f.t_med = f.t_min;
  CHECK(compute_fan_table(f, 255, 2700, 3, &keep) == ThermalStatus::BadFanTable);
  f = sample_fan();
  f.t_high = f.t_med;
  CHECK(compute_fan_table(f, 255, 2700, 3, &keep) == ThermalStatus::BadFanTable);
  f = sample_fan();
  f.cycle_delay = 0xFFFFFFFFu;
  CHECK(compute_fan_table(f, 255, 0xFFFFFFFFu, 3, &keep) == ThermalStatus::BadFanTable);
  CHECK_EQ(keep.fdo_max, 77);
  // The largest refresh period that fits.
  f.cycle_delay = 1600;
  CHECK(compute_fan_table(f, 255, 0xFFFFFFFFu, 3, &t) == ThermalStatus::Ok);
  CHECK_EQ(t.refresh_period, 0xFFFFFFFFu);
  // A falling PWM wraps as the 16-bit fields do.
  f = sample_fan();
  f.pwm_med = 1000;
  CHECK(compute_fan_table(f, 255, 2700, 3, &t) == ThermalStatus::Ok);
  CHECK_EQ(t.slope1, static_cast<uint16_t>((50 + 16ull * 255 * 64536 / 2000) / 100));
}

void test_encode() {
  FanTable t;
  CHECK(compute_fan_table(sample_fan(), 200, 2700, 7, &t) == ThermalStatus::Ok);
  t.fdo_mode = 0x0102;   // to see where the mode goes
  for (Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    Bytes b(kFanTableBytes + 4, 0xEE);
    encode_fan_table(g, t, ByteView(b.data(), b.size()));
    if (g == Generation::Gfx6) {
      CHECK_EQ(b[0], 0x02);   // one byte, then padding
      CHECK_EQ(b[1], 0);
    } else {
      CHECK_EQ(be16(b, 0), 0x0102);
    }
    CHECK_EQ(be16(b, 0x02), t.temp_min);
    CHECK_EQ(be16(b, 0x04), t.temp_med);
    CHECK_EQ(be16(b, 0x06), t.temp_max);
    CHECK_EQ(be16(b, 0x08), t.slope1);
    CHECK_EQ(be16(b, 0x0A), t.slope2);
    CHECK_EQ(be16(b, 0x0C), t.fdo_min);
    CHECK_EQ(be16(b, 0x0E), 1);
    CHECK_EQ(be16(b, 0x10), 5);
    CHECK_EQ(be16(b, 0x12), 1);
    CHECK_EQ(be16(b, 0x14), 5);
    CHECK_EQ(be16(b, 0x16), 0);   // the SMC's own current values
    CHECK_EQ(be16(b, 0x18), 0);
    CHECK_EQ(be16(b, 0x1A), 0);
    CHECK_EQ(be32(b, 0x1C), 168750);
    CHECK_EQ(be16(b, 0x20), 200);
    CHECK_EQ(b[0x22], 7);
    CHECK_EQ(b[0x23], 0);
    CHECK_EQ(b[36], 0xEE);   // nothing past the table
  }
}

void test_fan_table_random() {
  uint32_t seed = 0x5EEDu;
  auto next = [&seed] { seed = seed * 1103515245u + 12345u; return seed >> 8; };
  for (int round = 0; round < 20000; ++round) {
    FanParameters f;
    f.t_hyst = static_cast<uint8_t>(next());
    f.t_min = static_cast<uint16_t>(next() % 12000);
    f.t_med = static_cast<uint16_t>(next() % 12000);
    f.t_high = static_cast<uint16_t>(next() % 12000);
    f.t_max = static_cast<uint16_t>(next());
    f.pwm_min = static_cast<uint16_t>(next() % 10001);
    f.pwm_med = static_cast<uint16_t>(next() % 10001);
    f.pwm_high = static_cast<uint16_t>(next() % 10001);
    f.cycle_delay = next() % 4 == 0 ? next() << 8 : 100000;
    const uint32_t duty = next() % 256, xclk = next() % 4 == 0 ? next() << 8 : next() % 10000, sel = next() & 0xFF;
    FanTable t;
    t.fdo_max = 0x7777;
    const ThermalStatus s = compute_fan_table(f, duty, xclk, sel, &t);
    const unsigned long long refresh = static_cast<unsigned long long>(f.cycle_delay) * xclk / 1600;
    if (duty == 0 || f.t_med == f.t_min || f.t_high == f.t_med || refresh > 0xFFFFFFFFull) {
      CHECK(s == ThermalStatus::BadFanTable);
      CHECK_EQ(t.fdo_max, 0x7777);
      continue;
    }
    CHECK(s == ThermalStatus::Ok);
    const auto wrap = [](int v) { return static_cast<unsigned long long>(static_cast<uint16_t>(v)); };
    CHECK_EQ(t.fdo_min, static_cast<uint16_t>(f.pwm_min * duty / 10000));
    CHECK_EQ(t.slope1, static_cast<uint16_t>((50 + 16ull * duty * wrap(f.pwm_med - f.pwm_min) / wrap(f.t_med - f.t_min)) / 100));
    CHECK_EQ(t.slope2, static_cast<uint16_t>((50 + 16ull * duty * wrap(f.pwm_high - f.pwm_med) / wrap(f.t_high - f.t_med)) / 100));
    CHECK_EQ(t.temp_min, (50 + f.t_min) / 100);
    CHECK_EQ(t.temp_med, (50 + f.t_med) / 100);
    CHECK_EQ(t.temp_max, (50 + f.t_max) / 100);
    CHECK_EQ(t.hys_down, f.t_hyst);
    CHECK_EQ(t.refresh_period, refresh);
    CHECK_EQ(t.fdo_max, duty);
    CHECK_EQ(t.temp_src, sel);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------

struct OpenedPowerPlay {
  Bytes bytes;
  amd_atom::AmdAtomImage image;
  amd_atom::AmdAtomPowerPlay pp;
  bool open(const Bytes& body) {
    amdatomtest::ImageBuilder builder;
    (void)builder.data(amd_atom::data::kPowerPlayInfo, body, 5, 1);
    bytes = builder.build();
    return image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None && pp.open(image) == amd_atom::AtomError::None;
  }
};

// The fake board's table (body offsets are table offsets - 4) with a fan table of `format` at 0x2A0.
Bytes powerplay_with_fan(uint8_t format, uint8_t fan_parameters) {
  Bytes b = amdsitest::ci_powerplay();
  auto u8 = [&b](uint32_t at, uint32_t v) { b[at - 4] = static_cast<uint8_t>(v); };
  auto u16 = [&](uint32_t at, uint32_t v) { u8(at, v & 0xFF); u8(at + 1, v >> 8); };
  u8(0x1C, fan_parameters);   // sThermalController.ucFanParameters
  const uint32_t f = 0x2A0;
  u8(f, format); u8(f + 1, 6);
  u16(f + 2, 4000); u16(f + 4, 6000); u16(f + 6, 8000);
  u16(f + 8, 1500); u16(f + 0xA, 4000); u16(f + 0xC, 7000);
  u16(f + 0xE, 10500);
  u8(f + 0x10, 1); u16(f + 0x11, 8800); u16(f + 0x13, 0x1234);
  return b;
}

void test_fan_parameters() {
  static OpenedPowerPlay o;
  CHECK(o.open(powerplay_with_fan(3, 0x02)));
  FanParameters f;
  CHECK(fan_parameters_from_powerplay(o.pp, &f) == ThermalStatus::Ok);
  CHECK(f.ucode_fan_control);
  CHECK(!f.no_fan);
  CHECK_EQ(f.pulses_per_revolution, 2);
  CHECK_EQ(f.t_hyst, 6);
  CHECK_EQ(f.t_min, 4000);
  CHECK_EQ(f.t_med, 6000);
  CHECK_EQ(f.t_high, 8000);
  CHECK_EQ(f.pwm_min, 1500);
  CHECK_EQ(f.pwm_med, 4000);
  CHECK_EQ(f.pwm_high, 7000);
  CHECK_EQ(f.t_max, 10500);
  CHECK_EQ(f.cycle_delay, 100000);
  CHECK_EQ(f.control_mode, 1);
  CHECK_EQ(f.pwm_max, 8800);
  CHECK_EQ(f.output_sensitivity, 0x1234);
  CHECK(!f.fuzzy);
  // Format 1: t_max is the default, no format 3 fields; the board has no fan.
  static OpenedPowerPlay o1;
  CHECK(o1.open(powerplay_with_fan(1, 0x80)));
  CHECK(fan_parameters_from_powerplay(o1.pp, &f) == ThermalStatus::Ok);
  CHECK(f.ucode_fan_control);
  CHECK(f.no_fan);
  CHECK_EQ(f.t_max, kFanTMaxDefault);
  CHECK_EQ(f.pwm_max, 0);
  CHECK_EQ(f.output_sensitivity, kFanOutputSensitivityDefault);
  // Format 2: t_max from the table, the sensitivity default.
  static OpenedPowerPlay o2;
  CHECK(o2.open(powerplay_with_fan(2, 0)));
  CHECK(fan_parameters_from_powerplay(o2.pp, &f) == ThermalStatus::Ok);
  CHECK_EQ(f.t_max, 10500);
  CHECK_EQ(f.output_sensitivity, kFanOutputSensitivityDefault);
  // No fan table offset: no SMC fan control.
  Bytes none = powerplay_with_fan(3, 0);
  none[0x2A - 4] = 0;
  none[0x2B - 4] = 0;
  static OpenedPowerPlay o3;
  CHECK(o3.open(none));
  CHECK(fan_parameters_from_powerplay(o3.pp, &f) == ThermalStatus::Ok);
  CHECK(!f.ucode_fan_control);
  // A table cut inside the fan table: refused, the output untouched.
  int cuts_checked = 0;
  for (uint32_t cut = 0x2A0 + 1; cut < 0x2A0 + 0x15; ++cut) {
    Bytes b = powerplay_with_fan(3, 0);
    b.resize(cut - 4);
    static OpenedPowerPlay oc;
    if (!oc.open(b)) continue;   // a header the cut makes unreadable is the PowerPlay reader's refusal
    FanParameters keep;
    keep.t_hyst = 99;
    CHECK(fan_parameters_from_powerplay(oc.pp, &keep) == ThermalStatus::BadTable);
    CHECK_EQ(keep.t_hyst, 99);
    ++cuts_checked;
  }
  CHECK_EQ(cuts_checked, 0x14);
  // Every bit of the fan table flipped: either read (and the values within their 16-bit fields) or refused, never past the table.
  for (uint32_t bit = 0; bit < 0x15 * 8; ++bit) {
    Bytes b = powerplay_with_fan(3, 0);
    b[0x2A0 - 4 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    static OpenedPowerPlay of;
    CHECK(of.open(b));
    FanParameters got;
    const ThermalStatus s = fan_parameters_from_powerplay(of.pp, &got);
    // A format byte that names FANTABLE4 or 5 asks for fields past the end of the table: refused.
    const uint8_t format = b[0x2A0 - 4];
    CHECK(s == (format >= 4 ? ThermalStatus::BadTable : ThermalStatus::Ok));
    if (s == ThermalStatus::Ok) CHECK(got.ucode_fan_control);
    FanTable t;
    (void)compute_fan_table(got, 255, 2700, 0, &t);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void check_range(Board& b, uint32_t high, uint32_t low) {
  const uint32_t v = b.peek(b.regs.thermal_int);
  CHECK_EQ((v >> 8) & 0xFF, high);
  CHECK_EQ((v >> 16) & 0xFF, low);
}

void test_start_gfx6() {
  Board b(Gen::Gfx6, kFanTable6);
  CHECK(b.thermal.start(sample_fan(), 2700) == ThermalStatus::Ok);
  CHECK(b.gpu.messages == (std::vector<uint32_t>{kMsgEnableThermal6, kMsgHalt, kMsgFlush, kMsgResume, kMsgStartFan}));
  // The range and DIG_THERM_DPM; the alert masks cleared, the other bits kept.
  check_range(b, 120, 90);
  CHECK_EQ(b.peek(b.regs.thermal_int), 0xC00000FFu | (120u << 8) | (90u << 16));
  CHECK_EQ(b.peek(b.regs.thermal_ctrl), (0xFFC03FFFu) | (120u << 14));
  // Tachometer: EDGE_PER_REV = 1, TACH_PWM_RESP_RATE 0x28; static mode 1 with TMIN 0.
  CHECK_EQ(b.peek(b.regs.tach_ctrl), 0xF0u | 1u);
  CHECK_EQ(b.peek(b.regs.fdo2), (0x28u << 25) | (1u << 11) | 0x00F00000u);
  CHECK(b.thermal.ucode_fan_control());
  CHECK(b.thermal.smc_controls_fan());
  CHECK(!b.thermal.in_default_mode());
  CHECK_EQ(b.thermal.fan_control_mode(), 0);
  // The fan table in SMC RAM, big-endian, with TEMP_SEL 3.
  const Bytes t = b.table_bytes(kFanTable6);
  FanTable want;
  CHECK(compute_fan_table(sample_fan(), 255, 2700, 3, &want) == ThermalStatus::Ok);
  Bytes expect(kFanTableBytes);
  encode_fan_table(Generation::Gfx6, want, ByteView(expect.data(), expect.size()));
  CHECK(t == expect);
  // Stop: fan control stopped, the default mode (2, TMIN 0x40) back, the alert masked (no GFX6 message for that).
  b.gpu.messages.clear();
  CHECK(b.thermal.stop() == ThermalStatus::Ok);
  CHECK(b.gpu.messages == (std::vector<uint32_t>{kMsgStopFan}));
  CHECK_EQ(b.peek(b.regs.fdo2), (0x28u << 25) | (2u << 11) | 0x40u | 0x00F00000u);
  CHECK_EQ(b.peek(b.regs.thermal_int) & 0x03000000u, 0x03000000u);
  CHECK(b.thermal.in_default_mode());
  CHECK(!b.thermal.smc_controls_fan());
}

void test_start_gfx7() {
  Board b(Gen::Gfx7, kFanTable7);
  CHECK(b.thermal.start(sample_fan(), 2500) == ThermalStatus::Ok);
  CHECK(b.gpu.messages == (std::vector<uint32_t>{kMsgThermalEnable7, kMsgStartFan}));
  CHECK_EQ(b.gpu.arguments.size(), 2u);
  if (b.gpu.arguments.size() == 2) CHECK_EQ(b.gpu.arguments[1], kFanControlTable);
  check_range(b, 120, 90);
  CHECK_EQ(b.peek(b.regs.thermal_ctrl), 0xFFC03FFFu);   // 5.11: only INTH / INTL
  CHECK_EQ(b.peek(b.regs.fdo2), (0x28u << 25) | (1u << 11) | 0x00F00000u);
  FanTable want;
  CHECK(compute_fan_table(sample_fan(), 255, 2500, 3, &want) == ThermalStatus::Ok);
  Bytes expect(kFanTableBytes);
  encode_fan_table(Generation::Gfx7, want, ByteView(expect.data(), expect.size()));
  CHECK(b.table_bytes(kFanTable7) == expect);
  b.gpu.messages.clear();
  CHECK(b.thermal.stop() == ThermalStatus::Ok);
  CHECK(b.gpu.messages == (std::vector<uint32_t>{kMsgStopFan, kMsgThermalDisable7}));
  // Fuzzy fan control: parameter 0, then the BIOS maximum PWM.
  Board z(Gen::Gfx7, kFanTable7);
  FanParameters f = sample_fan();
  f.fuzzy = true;
  CHECK(z.thermal.start(f, 2500) == ThermalStatus::Ok);
  CHECK(z.gpu.messages == (std::vector<uint32_t>{kMsgThermalEnable7, kMsgStartFan, kMsgSetFanPwmMax}));
  CHECK(z.gpu.arguments.size() == 3 && z.gpu.arguments[1] == kFanControlFuzzy && z.gpu.arguments[2] == 9000);
}

void test_no_smc_fan_control() {
  for (Gen g : {Gen::Gfx6, Gen::Gfx7}) {
    const uint32_t alert = g == Gen::Gfx6 ? kMsgEnableThermal6 : kMsgThermalEnable7;
    {
      // No fan table in the BIOS: the alert only, the fan in its default mode.
      Board b(g, g == Gen::Gfx6 ? kFanTable6 : kFanTable7);
      FanParameters f = sample_fan();
      f.ucode_fan_control = false;
      f.pulses_per_revolution = 0;
      CHECK(b.thermal.start(f, 2700) == ThermalStatus::Ok);
      CHECK(b.gpu.messages == (std::vector<uint32_t>{alert}));
      CHECK_EQ(b.peek(b.regs.tach_ctrl), 0xF0u);   // no pulses: EDGE_PER_REV kept
      CHECK(b.thermal.in_default_mode());
      CHECK(!b.thermal.ucode_fan_control());
    }
    // A zero table address, duty100 0, an unbuildable table: SMC fan control off after the (GFX6) halt and resume, nothing uploaded.
    for (int why = 0; why < 3; ++why) {
      Board b(g, why == 0 ? 0 : (g == Gen::Gfx6 ? kFanTable6 : kFanTable7));
      FanParameters f = sample_fan();
      if (why == 1) b.poke(b.regs.fdo1, 0xAB00);
      if (why == 2) f.t_med = f.t_min;
      const Bytes before = b.table_bytes(g == Gen::Gfx6 ? kFanTable6 : kFanTable7);
      CHECK(b.thermal.start(f, 2700) == ThermalStatus::Ok);
      if (g == Gen::Gfx6) {
        CHECK(b.gpu.messages == (std::vector<uint32_t>{alert, kMsgHalt, kMsgFlush, kMsgResume}));
      } else {
        CHECK(b.gpu.messages == (std::vector<uint32_t>{alert}));
      }
      CHECK(!b.thermal.ucode_fan_control());
      CHECK(!b.thermal.smc_controls_fan());
      CHECK(b.thermal.in_default_mode());
      CHECK(b.table_bytes(g == Gen::Gfx6 ? kFanTable6 : kFanTable7) == before);
    }
    {
      // A table address at the end of SMC RAM: the upload is refused, SMC fan control off.
      Board b(g, g == Gen::Gfx6 ? 0x10000 + 0xF458 - 8 : 0x20000 + 0x1FDEC - 4);
      CHECK(b.thermal.start(sample_fan(), 2700) == ThermalStatus::Ok);
      CHECK(!b.thermal.ucode_fan_control());
      CHECK(b.gpu.messages.back() != kMsgStartFan);
    }
    {
      // The board has no fan: no SMC fan control even with a table.
      Board b(g, g == Gen::Gfx6 ? kFanTable6 : kFanTable7);
      FanParameters f = sample_fan();
      f.no_fan = true;
      CHECK(b.thermal.start(f, 2700) == ThermalStatus::Ok);
      CHECK(b.gpu.messages == (std::vector<uint32_t>{alert}));
      uint32_t p = 0;
      CHECK(b.thermal.fan_speed_percent(&p) == ThermalStatus::NoFan);
      CHECK(b.thermal.set_fan_speed_percent(10) == ThermalStatus::NoFan);
      CHECK(b.thermal.fan_speed_rpm(&p) == ThermalStatus::NoFan);
      CHECK(b.thermal.set_fan_speed_rpm(1000) == ThermalStatus::NoFan);
    }
  }
}

void test_message_failures() {
  {
    // GFX6: each message of the start refused in turn.
    const std::vector<uint32_t> order{kMsgEnableThermal6, kMsgHalt, kMsgFlush, kMsgResume, kMsgStartFan};
    for (size_t i = 0; i < order.size(); ++i) {
      Board b(Gen::Gfx6, kFanTable6);
      b.fail.insert(order[i]);
      const uint32_t fdo2 = b.peek(b.regs.fdo2);
      CHECK(b.thermal.start(sample_fan(), 2700) == ThermalStatus::SmcFailed);
      CHECK(b.gpu.messages == std::vector<uint32_t>(order.begin(), order.begin() + static_cast<long>(i) + 1));
      CHECK(!b.thermal.smc_controls_fan());
      CHECK(b.thermal.in_default_mode());
      CHECK_EQ(b.peek(b.regs.fdo2) & ~(0x7Fu << 25), fdo2 & ~(0x7Fu << 25));   // only the response rate changed
    }
    // The halt never goes idle.
    Board b(Gen::Gfx6, kFanTable6);
    b.gpu.on_smc_read(kSmcClock, [](uint32_t) { return 1u << 24; });
    CHECK(b.thermal.start(sample_fan(), 2700) == ThermalStatus::SmcFailed);
    CHECK(b.gpu.messages == (std::vector<uint32_t>{kMsgEnableThermal6, kMsgHalt}));
  }
  {
    const std::vector<uint32_t> order{kMsgThermalEnable7, kMsgStartFan};
    for (size_t i = 0; i < order.size(); ++i) {
      Board b(Gen::Gfx7, kFanTable7);
      b.fail.insert(order[i]);
      CHECK(b.thermal.start(sample_fan(), 2700) == ThermalStatus::SmcFailed);
      CHECK(b.gpu.messages == std::vector<uint32_t>(order.begin(), order.begin() + static_cast<long>(i) + 1));
      CHECK(b.thermal.in_default_mode());
    }
    Board z(Gen::Gfx7, kFanTable7);
    z.fail.insert(kMsgSetFanPwmMax);
    FanParameters f = sample_fan();
    f.fuzzy = true;
    CHECK(z.thermal.start(f, 2700) == ThermalStatus::SmcFailed);
    CHECK(!z.thermal.smc_controls_fan());
  }
  {
    // The SMC not running: nothing is sent, the start fails at the alert.
    Board b(Gen::Gfx7, kFanTable7);
    b.gpu.smc_poke(kSmcPc, 0);
    CHECK(b.thermal.start(sample_fan(), 2700) == ThermalStatus::SmcFailed);
    CHECK(b.gpu.messages.empty());
  }
  {
    // Stop runs every step: a refused StopFanControl still restores the mode and masks the alert.
    Board b(Gen::Gfx7, kFanTable7);
    CHECK(b.thermal.start(sample_fan(), 2700) == ThermalStatus::Ok);
    b.fail.insert(kMsgStopFan);
    b.gpu.messages.clear();
    CHECK(b.thermal.stop() == ThermalStatus::SmcFailed);
    CHECK(b.gpu.messages == (std::vector<uint32_t>{kMsgStopFan, kMsgThermalDisable7}));
    CHECK(b.thermal.in_default_mode());
    CHECK_EQ(b.peek(b.regs.thermal_int) & 0x03000000u, 0x03000000u);
    b.fail = {kMsgThermalDisable7};
    CHECK(b.thermal.enable_alert(false) == ThermalStatus::SmcFailed);
  }
}

void test_range() {
  for (Gen g : {Gen::Gfx6, Gen::Gfx7}) {
    Board b(g, 0);
    CHECK(b.thermal.set_temperature_range(-5000, 300000) == ThermalStatus::Ok);
    check_range(b, 255, 0);
    CHECK_EQ(b.thermal.range_low_milli(), 0);
    CHECK_EQ(b.thermal.range_high_milli(), 255000);
    CHECK(b.thermal.set_temperature_range(45500, 100999) == ThermalStatus::Ok);
    check_range(b, 100, 45);
    if (g == Gen::Gfx6) CHECK_EQ((b.peek(b.regs.thermal_ctrl) >> 14) & 0xFF, 100);
    const uint32_t before = b.peek(b.regs.thermal_int);
    CHECK(b.thermal.set_temperature_range(90000, 80000) == ThermalStatus::BadRange);
    CHECK(b.thermal.set_temperature_range(300000, 280000) == ThermalStatus::Ok);   // both clamp to 255
    check_range(b, 255, 255);
    b.poke(b.regs.thermal_int, before);
    CHECK(b.thermal.set_temperature_range(-1000, -2000) == ThermalStatus::Ok);       // both clamp to 0
    check_range(b, 0, 0);
    CHECK(b.gpu.messages.empty());
  }
}

void test_manual() {
  for (Gen g : {Gen::Gfx6, Gen::Gfx7}) {
    Board b(g, g == Gen::Gfx6 ? kFanTable6 : kFanTable7);
    uint32_t value = 0;
    CHECK(b.thermal.fan_speed_rpm(&value) == ThermalStatus::NoXclk);   // before start
    CHECK(b.thermal.start(sample_fan(), 2700) == ThermalStatus::Ok);
    // Percent from FDO_PWM_DUTY.
    b.poke(b.regs.thermal_status, (128u << 9) | 0x1FF);
    CHECK(b.thermal.fan_speed_percent(&value) == ThermalStatus::Ok);
    CHECK_EQ(value, 50);   // 128 * 100 / 255
    b.poke(b.regs.fdo1, 100);
    CHECK(b.thermal.fan_speed_percent(&value) == ThermalStatus::Ok);
    CHECK_EQ(value, 100);  // 128 of 100: held at 100
    b.poke(b.regs.fdo1, 0);
    CHECK(b.thermal.fan_speed_percent(&value) == ThermalStatus::NoDuty);
    b.poke(b.regs.fdo1, 255);
    // Manual settings are refused while the SMC controls the fan.
    CHECK(b.thermal.set_fan_speed_percent(40) == ThermalStatus::SmcControlsFan);
    CHECK(b.thermal.set_fan_speed_rpm(1500) == ThermalStatus::SmcControlsFan);
    CHECK(b.thermal.set_fan_control_mode(8) == ThermalStatus::BadMode);
    // A refused StopFanControl keeps the SMC in charge.
    b.fail = {kMsgStopFan};
    b.gpu.messages.clear();
    CHECK(b.thermal.set_fan_control_mode(1) == ThermalStatus::SmcFailed);
    CHECK(b.thermal.smc_controls_fan());
    b.fail.clear();
    // Manual mode 1: StopFanControl, the static mode.
    b.gpu.messages.clear();
    CHECK(b.thermal.set_fan_control_mode(1) == ThermalStatus::Ok);
    CHECK(b.gpu.messages == (std::vector<uint32_t>{kMsgStopFan}));
    CHECK(!b.thermal.smc_controls_fan());
    CHECK_EQ(b.thermal.fan_control_mode(), 1);
    b.poke(b.regs.fdo0, 0xFFFFFF00u);
    CHECK(b.thermal.set_fan_speed_percent(40) == ThermalStatus::Ok);
    CHECK_EQ(b.peek(b.regs.fdo0), 0xFFFFFF00u | 102);   // 40 * 255 / 100
    CHECK(b.thermal.set_fan_speed_percent(100) == ThermalStatus::Ok);
    CHECK_EQ(b.peek(b.regs.fdo0) & 0xFF, 255);
    CHECK(b.thermal.set_fan_speed_percent(101) == ThermalStatus::BadPercent);
    CHECK_EQ(b.peek(b.regs.fdo0) & 0xFF, 255);
    b.poke(b.regs.fdo1, 0);
    CHECK(b.thermal.set_fan_speed_percent(10) == ThermalStatus::NoDuty);
    b.poke(b.regs.fdo1, 255);
    // RPM.
    b.poke(b.regs.tach_status, 0);
    CHECK(b.thermal.fan_speed_rpm(&value) == ThermalStatus::NoTach);
    b.poke(b.regs.tach_status, 1000000);
    CHECK(b.thermal.fan_speed_rpm(&value) == ThermalStatus::Ok);
    CHECK_EQ(value, 1620);   // 60 * 2700 * 10000 / 1000000
    b.poke(b.regs.tach_status, 1);
    CHECK(b.thermal.fan_speed_rpm(&value) == ThermalStatus::Ok);
    CHECK_EQ(value, 1620000000u);
    const uint32_t tach = b.peek(b.regs.tach_ctrl);
    CHECK(b.thermal.set_fan_speed_rpm(1500) == ThermalStatus::Ok);
    CHECK_EQ(b.peek(b.regs.tach_ctrl), (tach & 7u) | (135000u << 3));   // 1.62e9 / (8 * 1500)
    CHECK_EQ(b.thermal.fan_control_mode(), kFdoPwmModeStaticRpm);
    CHECK(b.thermal.set_fan_speed_rpm(0) == ThermalStatus::BadRpm);
    CHECK(b.thermal.set_fan_speed_rpm(0xFFFFFFFFu) == ThermalStatus::BadRpm);   // a target period of 0
    CHECK_EQ(b.peek(b.regs.tach_ctrl), (tach & 7u) | (135000u << 3));
    // Automatic again: SMC fan control restarted with the static mode.
    b.gpu.messages.clear();
    CHECK(b.thermal.set_fan_control_mode(0) == ThermalStatus::Ok);
    CHECK(b.gpu.messages == (std::vector<uint32_t>{kMsgStartFan}));
    CHECK(b.thermal.smc_controls_fan());
    CHECK_EQ(b.thermal.fan_control_mode(), 0);
    CHECK_EQ((b.peek(b.regs.fdo2) >> 11) & 7, 1);
  }
  // Without SMC fan control, automatic restores the default mode the first static mode saved.
  for (Gen g : {Gen::Gfx6, Gen::Gfx7}) {
    Board b(g, 0);
    FanParameters f = sample_fan();
    f.ucode_fan_control = false;
    CHECK(b.thermal.start(f, 2700) == ThermalStatus::Ok);
    CHECK_EQ(b.thermal.fan_control_mode(), 2);
    CHECK(b.thermal.set_fan_control_mode(3) == ThermalStatus::Ok);
    CHECK(b.thermal.set_fan_control_mode(4) == ThermalStatus::Ok);   // the saved default stays mode 2, TMIN 0x40
    CHECK_EQ(b.peek(b.regs.fdo2) & 0xFF, 0);
    b.gpu.messages.clear();
    CHECK(b.thermal.set_fan_control_mode(0) == ThermalStatus::Ok);
    CHECK(b.gpu.messages.empty());
    CHECK_EQ((b.peek(b.regs.fdo2) >> 11) & 7, 2);
    CHECK_EQ(b.peek(b.regs.fdo2) & 0xFF, 0x40);
    CHECK(b.thermal.in_default_mode());
  }
}

void test_apu() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiSmc smc(access, Chip::Kaveri);
  AmdSiThermal thermal(access, smc, Chip::Kaveri);
  uint32_t v = 0;
  CHECK(thermal.start(sample_fan(), 2700) == ThermalStatus::NotDiscrete);
  CHECK(thermal.stop() == ThermalStatus::NotDiscrete);
  CHECK(thermal.set_temperature_range(0, 1000) == ThermalStatus::NotDiscrete);
  CHECK(thermal.enable_alert(true) == ThermalStatus::NotDiscrete);
  CHECK(thermal.fan_speed_percent(&v) == ThermalStatus::NotDiscrete);
  CHECK(thermal.set_fan_speed_percent(1) == ThermalStatus::NotDiscrete);
  CHECK(thermal.set_fan_control_mode(1) == ThermalStatus::NotDiscrete);
  CHECK(thermal.fan_speed_rpm(&v) == ThermalStatus::NotDiscrete);
  CHECK(thermal.set_fan_speed_rpm(1) == ThermalStatus::NotDiscrete);
  CHECK_EQ(thermal.fan_control_mode(), 0);
  CHECK(gpu.messages.empty());
  CHECK(gpu.smc_writes().empty());
  for (ThermalStatus s : {ThermalStatus::Ok, ThermalStatus::NotDiscrete, ThermalStatus::BadTable, ThermalStatus::BadFanTable,
                          ThermalStatus::BadRange, ThermalStatus::NoFan, ThermalStatus::NoDuty, ThermalStatus::SmcControlsFan,
                          ThermalStatus::BadPercent, ThermalStatus::BadMode, ThermalStatus::BadRpm, ThermalStatus::NoXclk, ThermalStatus::NoTach,
                          ThermalStatus::SmcFailed}) {
    CHECK(thermal_status_name(s) != nullptr);
  }
}

void test_threads() {
  // Several threads on one controller (the fake's own mailbox, no failure hook): ranges, manual speeds and reads interleave; every
  // register stays a value one of them wrote.
  Board b(Gen::Gfx7, kFanTable7, false);
  FanParameters f = sample_fan();
  f.ucode_fan_control = false;
  CHECK(b.thermal.start(f, 2700) == ThermalStatus::Ok);
  CHECK(b.thermal.set_fan_control_mode(1) == ThermalStatus::Ok);
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&b, &errors, t] {
      for (int i = 0; i < 300; ++i) {
        uint32_t v = 0;
        if (b.thermal.set_temperature_range(40000 + 1000 * t, 100000 + 1000 * t) != ThermalStatus::Ok) ++errors;
        if (b.thermal.set_fan_speed_percent(static_cast<uint32_t>(10 * t)) != ThermalStatus::Ok) ++errors;
        if (b.thermal.fan_speed_percent(&v) != ThermalStatus::Ok || v > 100) ++errors;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(errors.load(), 0);
  const uint32_t v = b.peek(b.regs.thermal_int);
  const uint32_t high = (v >> 8) & 0xFF, low = (v >> 16) & 0xFF;
  CHECK(high >= 100 && high <= 103 && low == high - 60);
  const uint32_t duty = b.peek(b.regs.fdo0) & 0xFF;
  CHECK(duty == 0 || duty == 25 || duty == 51 || duty == 76);
}

}  // namespace

int main() {
  test_fan_table_by_hand();
  test_encode();
  test_fan_table_random();
  test_fan_parameters();
  test_start_gfx6();
  test_start_gfx7();
  test_no_smc_fan_control();
  test_message_failures();
  test_range();
  test_manual();
  test_apu();
  test_threads();
  if (g_failed) {
    printf("AmdSiThermalTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiThermalTest: all passed\n");
  return 0;
}
