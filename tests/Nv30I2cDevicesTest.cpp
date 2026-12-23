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

// The external I2C display devices of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md section 12, "External I2C devices";
// NV30NV40.I2cDevices.md): the SiI 164 address rule, identification, partner, programming order and power rule; the CH7006 PLL search
// against the companion's N/M column, the black levels against the data sheet's recommendations, the subcarrier choice per norm, the
// position against an independent floating-point evaluation of the formula, the register image, probe/save/restore with the read-back
// swap, the sense cycle, the load order, resume, and a bus that fails at every transfer index.
#include <cmath>
#include "FakeNv30Check.hpp"
#include "FakeNv30I2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30I2cDevices.hpp"

using namespace hardware::nv_nv30;
using nv30test::FakeI2cBus;
using hardware::nv_vbios::NvVbiosDcbOutput;
using hardware::nv_vbios::NvVbiosI2cStatus;

namespace {

// ---- SiI 164 ----

void sil164_address() {
  NvVbiosDcbOutput o;
  o.type = hardware::nv_vbios::kDcbOutputTmds;
  o.location = 1;
  CHECK(nv30_sil164_address(o, 0x30) == 0x38);
  o.tmds_slave = 7;
  CHECK(nv30_sil164_address(o, 0x30) == 0x3a);
  CHECK(nv30_sil164_address(o, 0x22) == 0x3a);
  CHECK(nv30_sil164_address(o, 0x40) == 0x38);   // DCB 4.0: the old field is not read
  o.extdev = 7;
  CHECK(nv30_sil164_address(o, 0x40) == 0x3a);
  o.extdev = 1;
  CHECK(nv30_sil164_address(o, 0x40) == 0x38);
  CHECK(nv30_sil164_shared(2, 0x38, 2, 0x38));
  CHECK(!nv30_sil164_shared(2, 0x38, 3, 0x38));
  CHECK(!nv30_sil164_shared(2, 0x38, 2, 0x3a));
}

void sil164_probe() {
  FakeI2cBus empty;
  Nv30Sil164 none(empty, 0x38);
  CHECK(none.probe() == Nv30Status::NoDevice);
  CHECK(!none.present());
  CHECK(none.program(100000) == Nv30Status::Unsupported);

  FakeI2cBus wrong;
  wrong.add_sil164(0x38).regs[0x02] = 0x07;   // another device ID
  Nv30Sil164 w(wrong, 0x38);
  CHECK(w.probe() == Nv30Status::NoDevice);

  FakeI2cBus hung;
  hung.add_sil164(0x38);
  hung.fail_after = 0;
  hung.failure = NvVbiosI2cStatus::Timeout;
  Nv30Sil164 h(hung, 0x38);
  CHECK(h.probe() == Nv30Status::Timeout);

  FakeI2cBus single;
  single.add_sil164(0x3a);
  Nv30Sil164 s(single, 0x3a);
  CHECK(s.probe() == Nv30Status::Ok);
  CHECK(s.present() && !s.has_partner());
  CHECK(s.max_clock_khz() == 165000);
  CHECK(single.log.size() == 5 && single.log[4].kind == 'p' && single.log[4].address == 0x39);
  // A hung bus during the partner probe is a failure, not "no partner".
  FakeI2cBus late;
  late.add_sil164(0x38);
  late.fail_after = 4;
  late.failure = NvVbiosI2cStatus::Timeout;
  Nv30Sil164 l(late, 0x38);
  CHECK(l.probe() == Nv30Status::Timeout);
  CHECK(!l.present());

  FakeI2cBus dual;
  dual.add_sil164(0x38);
  dual.add_sil164(0x39);
  Nv30Sil164 d(dual, 0x38);
  CHECK(d.probe() == Nv30Status::Ok);
  CHECK(d.has_partner() && d.max_clock_khz() == 330000);
}

void sil164_program() {
  FakeI2cBus bus;
  bus.add_sil164(0x38);
  Nv30Sil164 s(bus, 0x38);
  CHECK(s.probe() == Nv30Status::Ok);
  CHECK(s.check_clock(31999) == Nv30Status::BadArgument);
  CHECK(s.check_clock(32000) == Nv30Status::Ok);
  CHECK(s.check_clock(165000) == Nv30Status::Ok);
  bus.log.clear();
  CHECK(s.program(165001) == Nv30Status::BadArgument);
  CHECK(s.program(20000) == Nv30Status::BadArgument);
  CHECK(bus.log.empty());   // nothing written for a refused clock
  CHECK(s.program(108000) == Nv30Status::Ok);
  const std::vector<std::pair<uint8_t, uint8_t>> expected = {{0x08, 0x32}, {0x09, 0x21}, {0x0a, 0x80}, {0x0c, 0x89},
                                                             {0x0e, 0x00}, {0x0d, 0x00}, {0x08, 0x33}};
  CHECK(bus.writes(0x38) == expected);
  CHECK(bus.log[6].kind == 'r' && bus.log[6].reg == 0x08);   // the power bit is a read-modify-write
  CHECK(bus.devices[0x38].regs[0x08] == 0x33);

  // Dual link: both get the settings first, 0x0d = 0x90 above 165 MHz, then both power on.
  FakeI2cBus dbus;
  dbus.add_sil164(0x38);
  dbus.add_sil164(0x39);
  Nv30Sil164 d(dbus, 0x38);
  CHECK(d.probe() == Nv30Status::Ok);
  dbus.log.clear();
  CHECK(d.program(330001) == Nv30Status::BadArgument);
  CHECK(d.program(268000) == Nv30Status::Ok);
  std::vector<uint8_t> order;
  for (const auto& t : dbus.log)
    if (t.kind == 'w') order.push_back(t.address);
  CHECK((order == std::vector<uint8_t>{0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x39, 0x39, 0x39, 0x39, 0x39, 0x39, 0x38, 0x39}));
  CHECK(dbus.devices[0x38].regs[0x0d] == 0x90 && dbus.devices[0x39].regs[0x0d] == 0x90);
  CHECK((dbus.devices[0x38].regs[0x08] & 1) == 1 && (dbus.devices[0x39].regs[0x08] & 1) == 1);
  // Back to a single-link clock: the partner is powered off, its 0x0d back to 0.
  CHECK(d.program(100000) == Nv30Status::Ok);
  CHECK(dbus.devices[0x39].regs[0x08] == 0x32 && dbus.devices[0x39].regs[0x0d] == 0);
  CHECK(dbus.devices[0x38].regs[0x08] == 0x33);

  // A failure at every transfer index is returned.
  for (int64_t n = 0; n < 16; ++n) {
    FakeI2cBus f;
    f.add_sil164(0x38);
    f.add_sil164(0x39);
    Nv30Sil164 t(f, 0x38);
    CHECK(t.probe() == Nv30Status::Ok);
    f.fail_after = n;
    // 16 transfers: 12 settings writes, then a read and a write of 0x08 on each transmitter.
    CHECK(t.program(200000) == Nv30Status::NoDevice);
  }
}

// ---- CH7006 ----

void ch7006_pll() {
  // The search reproduces the companion's Linux N, M and frequency for every mode.
  for (const Nv30Ch7006ModeRow& row : kNv30Ch7006ModeList) {
    uint16_t n = 0, m = 0;
    CHECK(nv30_ch7006_pll(row.clock_khz, &n, &m) == Nv30Status::Ok);
    CHECK(n == row.n && m == row.m);
    CHECK(14318u * (n + 2u) / (m + 2u) == row.pll_khz);
    CHECK((n < 108) == (row.pllcap == 1));
  }
  uint16_t n = 0, m = 0;
  CHECK(nv30_ch7006_pll(0, &n, &m) == Nv30Status::BadArgument);
}

void ch7006_levels() {
  // The data sheet's recommendations: 127 NTSC and PAL-M, 105 PAL, 100 NTSC-J.
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::NtscM, 50) == 127);
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::PalM, 50) == 127);
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::Pal, 50) == 105);
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::NtscJ, 50) == 100);
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::PalN, 50) == 127);
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::PalNc, 50) == 105);
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::Pal60, 50) == 105);
  // Brightness spans the register's 90-208 range.
  for (uint32_t i = 0; i < kNv30Ch7006Norms; ++i) {
    const auto norm = static_cast<Nv30Ch7006Norm>(i);
    CHECK(nv30_ch7006_black_level(norm, 0) == 90);
    CHECK(nv30_ch7006_black_level(norm, 100) == 208);
  }
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::Pal, 25) == 105 + (105 - 90) * -25 / 50);
  CHECK(nv30_ch7006_black_level(Nv30Ch7006Norm::Pal, 75) == 105 + (208 - 105) * 25 / 50);
  CHECK(nv30_interpolate(0, 2, 3, 50) == 2 && nv30_interpolate(0, 2, 3, 100) == 3 && nv30_interpolate(0, 2, 3, 0) == 0);
  CHECK(nv30_interpolate(0, 5, 7, 49) == 5);   // 5 + 5 * -1 / 50: the division truncates toward zero
  CHECK(nv30_interpolate(0, 5, 7, 40) == 4);
}

void ch7006_norms_and_modes() {
  // Families and the subcarrier column of each norm.
  const Nv30Ch7006ModeRow& pal_mode = kNv30Ch7006ModeList[14];    // 640x480 840x625 PAL
  const Nv30Ch7006ModeRow& ntsc_mode = kNv30Ch7006ModeList[16];   // 640x480 784x525 NTSC
  CHECK(pal_mode.pal_family && !ntsc_mode.pal_family);
  CHECK(nv30_ch7006_fsci(pal_mode, Nv30Ch7006Norm::Pal) == 644816848u);
  CHECK(nv30_ch7006_fsci(pal_mode, Nv30Ch7006Norm::PalN) == 644816848u);
  CHECK(nv30_ch7006_fsci(pal_mode, Nv30Ch7006Norm::PalNc) == 520967262u);
  CHECK(nv30_ch7006_fsci(pal_mode, Nv30Ch7006Norm::NtscM) == 0);
  CHECK(nv30_ch7006_fsci(ntsc_mode, Nv30Ch7006Norm::NtscM) == 623153737u);
  CHECK(nv30_ch7006_fsci(ntsc_mode, Nv30Ch7006Norm::NtscJ) == 623153737u);
  CHECK(nv30_ch7006_fsci(ntsc_mode, Nv30Ch7006Norm::PalM) == 622468952u);
  CHECK(nv30_ch7006_fsci(ntsc_mode, Nv30Ch7006Norm::Pal60) == 771837229u);
  CHECK(nv30_ch7006_fsci(ntsc_mode, Nv30Ch7006Norm::Pal) == 0);
  // Every mode of a family has a nonzero increment for each norm of that family.
  for (const Nv30Ch7006ModeRow& row : kNv30Ch7006ModeList)
    for (uint32_t i = 0; i < kNv30Ch7006Norms; ++i) {
      const auto norm = static_cast<Nv30Ch7006Norm>(i);
      CHECK((nv30_ch7006_fsci(row, norm) != 0) == (row.pal_family == nv30_ch7006_norm(norm).pal_like));
    }
  // The scale masks: PAL scale 1 lists 512x384 840x500, 720x400 1125x500, 640x400 1000x500, 640x480 840x625, 720x576, 800x600 960x750.
  uint32_t offered = 0;
  for (const Nv30Ch7006ModeRow& row : kNv30Ch7006ModeList) offered += nv30_ch7006_mode_offered(row, Nv30Ch7006Norm::Pal, 1);
  CHECK(offered == 6);
  CHECK(!nv30_ch7006_mode_offered(pal_mode, Nv30Ch7006Norm::Pal, 3));
  CHECK(!nv30_ch7006_mode_offered(pal_mode, Nv30Ch7006Norm::NtscM, 1));
  // Head modes: hsync from the encoder's input width.
  Nv30Ch7006HeadMode head;
  CHECK(nv30_ch7006_head_mode(kNv30Ch7006ModeList[19], &head) == Nv30Status::Ok);   // 720x576 in the 800x600 frame
  CHECK(head.hdisplay == 720 && head.hsync_start == 816 && head.hsync_end == 880 && head.htotal == 944);
  CHECK(head.vdisplay == 576 && head.vsync_start == 586 && head.vsync_end == 602 && head.vtotal == 625 && head.positive_sync);
  CHECK(nv30_ch7006_find_mode(Nv30Ch7006Norm::Pal, 29500, 720, 576, 944, 625) == &kNv30Ch7006ModeList[19]);
  CHECK(nv30_ch7006_find_mode(Nv30Ch7006Norm::NtscM, 29500, 720, 576, 944, 625) == nullptr);
  CHECK(nv30_ch7006_find_mode(Nv30Ch7006Norm::Pal, 29501, 720, 576, 944, 625) == nullptr);
  CHECK(nv30_ch7006_find_mode(Nv30Ch7006Norm::Pal, 29500, 720, 576, 944, 626) == nullptr);
  Nv30Ch7006ModeRow bad = kNv30Ch7006ModeList[0];
  bad.input_resolution = 5;
  CHECK(nv30_ch7006_head_mode(bad, &head) == Nv30Status::BadArgument);
}

// The position formula of step 13 evaluated in floating point (with Linux's truncated 32.32 operands made exact: the rounding of the
// formula itself is checked within one step).
void ch7006_position() {
  const uint32_t widths[5] = {512, 720, 640, 640, 800}, heights[5] = {384, 400, 400, 480, 600};
  for (const Nv30Ch7006ModeRow& row : kNv30Ch7006ModeList)
    for (uint32_t i = 0; i < kNv30Ch7006Norms; ++i) {
      const auto norm = static_cast<Nv30Ch7006Norm>(i);
      const Nv30Ch7006NormInfo& info = nv30_ch7006_norm(norm);
      if (info.pal_like != row.pal_family) continue;
      for (uint8_t margin : {0, 25, 50, 100}) {
        uint16_t hp = 0, vp = 0;
        nv30_ch7006_position(row, norm, margin, margin, &hp, &vp);
        const double scale = double(info.vtotal) / row.vtotal;
        const double aspect = double(widths[row.input_resolution]) / heights[row.input_resolution];
        const double h = std::floor(std::floor((info.hvirtual * aspect - row.width * scale) * margin * row.vtotal + 0.5) / info.vtotal / 100 / 4);
        double vl = info.vdisplay - std::floor(row.height * scale + 0.5) + info.voffset;
        vl = vl < 0 ? 0 : vl;
        const double v = std::floor(std::floor(vl * margin / 100) / 2);
        CHECK(h >= 0 && h <= 511 && v <= 511);
        CHECK(std::fabs(hp - h) <= 1);
        CHECK(std::fabs(vp - v) <= 1);
        if (margin == 0) CHECK(hp == 0 && vp == 0);
      }
    }
}

void ch7006_image() {
  // PAL, 640x480 in 840x625: N = 9, M = 4 (PLLCAP), sav = 840 - 656 = 184.
  const Nv30Ch7006ModeRow& row = kNv30Ch7006ModeList[14];
  Nv30Ch7006Settings settings;
  Nv30Ch7006State st;
  CHECK(nv30_ch7006_compute(row, settings, Nv30TvConnector::Composite, true, 0x0a, 0x2a, &st) == Nv30Status::Ok);
  const uint8_t* r = st.regs;
  CHECK(r[0x00] == (3 << 5 | 0 << 3 | 1));
  CHECK(r[0x01] == 0x29);              // flicker 2 into 5:4 and 3:2, 1 into 1:0
  CHECK(r[0x03] == 0);
  CHECK(r[0x04] == (5 | 0x40));        // PAL black level 0.3 < 0.339: 76 uA
  CHECK(r[0x06] == 0xc0);
  CHECK(r[0x07] == 184 && (r[0x08] & 4) == 0);
  CHECK(r[0x09] == 105);
  CHECK(r[0x0d] == 0);                 // negative syncs
  CHECK(r[0x0e] == (0x08 | 2));        // composite: S-Video DACs off
  CHECK(r[0x10] == 0 && r[0x17] == 0 && r[0x21] == 0);
  CHECK(r[0x11] == 5);
  CHECK(r[0x13] == 0 && r[0x14] == 4 && r[0x15] == 9);
  CHECK(r[0x20] == (0x0a | 0x10));
  const uint32_t fsci = 644816848u;
  for (uint32_t i = 0; i < 8; ++i) CHECK((r[0x18 + i] & 0xf) == ((fsci >> (28 - 4 * i)) & 0xf));
  CHECK((r[0x1b] & 0xf0) == 0x20 && (r[0x1c] & 0xf0) == 0);
  uint16_t hp = 0, vp = 0;
  nv30_ch7006_position(row, Nv30Ch7006Norm::Pal, 50, 50, &hp, &vp);
  CHECK(r[0x0a] == (hp & 0xff) && r[0x0b] == (vp & 0xff));
  CHECK((r[0x08] & 3) == (((hp >> 8) & 1) << 1 | ((vp >> 8) & 1)));

  // NTSC-M 800x600 1064x750: N = 449 (bits 9:8 = 1), M = 133, no PLLCAP (and an old PLLCAP bit is cleared), positive syncs, 71 uA.
  const Nv30Ch7006ModeRow& big = kNv30Ch7006ModeList[24];
  Nv30Ch7006Settings ntsc;
  ntsc.norm = Nv30Ch7006Norm::NtscM;
  CHECK(nv30_ch7006_compute(big, ntsc, Nv30TvConnector::SVideo, true, 0x1a, 0x2a, &st) == Nv30Status::Ok);
  CHECK(st.regs[0x00] == (4 << 5 | 1 << 3 | 5));
  CHECK(st.regs[0x04] == 5);
  CHECK(st.regs[0x09] == 127);
  CHECK(st.regs[0x0d] == 3);
  CHECK(st.regs[0x0e] == 0x08);        // S-Video: composite DAC off
  CHECK(st.regs[0x13] == (1 << 1) && st.regs[0x14] == 133 && st.regs[0x15] == (449 & 0xff));
  CHECK(st.regs[0x20] == 0x0a);
  CHECK(st.regs[0x07] == ((1064 & ~7) - (816 & ~7)));
  // Settings at the ends.
  ntsc.flicker = 100;
  ntsc.contrast = 100;
  CHECK(nv30_ch7006_compute(big, ntsc, Nv30TvConnector::Scart, true, 0x0a, 0x2a, &st) == Nv30Status::Ok);
  CHECK(st.regs[0x01] == (3 << 4 | 3 << 2 | 1) && st.regs[0x11] == 7 && st.regs[0x0e] == (0x08 | 0x10 | 3));
  ntsc.flicker = 0;
  ntsc.contrast = 0;
  CHECK(nv30_ch7006_compute(big, ntsc, Nv30TvConnector::Unknown, false, 0x0a, 0x2a, &st) == Nv30Status::Ok);
  CHECK(st.regs[0x01] == 1 && st.regs[0x11] == 0 && st.regs[0x0e] == (0x08 | 4));
  // Refusals.
  ntsc.flicker = 101;
  CHECK(nv30_ch7006_compute(big, ntsc, Nv30TvConnector::Unknown, true, 0x0a, 0x2a, &st) == Nv30Status::BadArgument);
  ntsc.flicker = 50;
  ntsc.scale = 3;
  CHECK(nv30_ch7006_compute(big, ntsc, Nv30TvConnector::Unknown, true, 0x0a, 0x2a, &st) == Nv30Status::BadArgument);
  ntsc.scale = 1;
  CHECK(nv30_ch7006_compute(big, ntsc, Nv30TvConnector::Component, true, 0x0a, 0x2a, &st) == Nv30Status::BadArgument);
  CHECK(nv30_ch7006_compute(row, ntsc, Nv30TvConnector::Unknown, true, 0x0a, 0x2a, &st) == Nv30Status::BadArgument);   // PAL mode
  Nv30Ch7006Settings bad_norm;
  bad_norm.norm = static_cast<Nv30Ch7006Norm>(7);
  CHECK(nv30_ch7006_check_settings(bad_norm) == Nv30Status::BadArgument);
  // Power levels.
  CHECK(nv30_ch7006_power(false, Nv30TvConnector::Composite, 0x2a) == 0x0c);
  CHECK(nv30_ch7006_power(false, Nv30TvConnector::Composite, 0x1f) == 0x09);
  CHECK(nv30_ch7006_power(true, Nv30TvConnector::Unknown, 0x2a) == 0x08);
  // Every mode and norm of its family computes, with SAV inside its 9 bits.
  for (const Nv30Ch7006ModeRow& m : kNv30Ch7006ModeList)
    for (uint32_t i = 0; i < kNv30Ch7006Norms; ++i) {
      Nv30Ch7006Settings s;
      s.norm = static_cast<Nv30Ch7006Norm>(i);
      const Nv30Status status = nv30_ch7006_compute(m, s, Nv30TvConnector::Composite, true, 0x0a, 0x2a, &st);
      CHECK((status == Nv30Status::Ok) == (m.pal_family == nv30_ch7006_norm(s.norm).pal_like));
    }
}

void ch7006_detect_decode() {
  CHECK(nv30_ch7006_decode_detect(0x00) == Nv30TvConnector::Scart);
  CHECK(nv30_ch7006_decode_detect(0x02) == Nv30TvConnector::SVideo);      // Y, C loaded
  CHECK(nv30_ch7006_decode_detect(0x0c) == Nv30TvConnector::Composite);   // CVBS loaded
  CHECK(nv30_ch7006_decode_detect(0x0e) == Nv30TvConnector::Unknown);
  CHECK(nv30_ch7006_decode_detect(0x0a) == Nv30TvConnector::Unknown);     // C loaded alone
  CHECK(nv30_ch7006_decode_detect(0x01) == Nv30TvConnector::Scart);       // bit 0 (SENSE) ignored
}

void ch7006_device() {
  FakeI2cBus empty;
  Nv30Ch7006 none(empty);
  CHECK(none.probe() == Nv30Status::NoDevice);
  Nv30TvConnector c = Nv30TvConnector::Composite;
  CHECK(none.detect(&c) == Nv30Status::Unsupported);
  CHECK(none.restore() == Nv30Status::Unsupported);
  CHECK(none.resume() == Nv30Status::Unsupported);

  FakeI2cBus bus;
  auto& dev = bus.add_ch7006(0x2a);
  dev.regs[0x01] = 0x36;   // as written by the VBIOS: reads back 0x39
  dev.regs[0x20] = 0x1e;
  Nv30Ch7006 enc(bus);
  CHECK(enc.probe() == Nv30Status::Ok);
  CHECK(enc.present() && enc.version_id() == 0x2a);
  CHECK(enc.saved().regs[0x01] == 0x36);   // swapped back to the written layout
  CHECK(enc.saved().regs[0x20] == 0x1e);
  CHECK(bus.log.front().kind == 'r' && bus.log.front().reg == 0x25);
  CHECK(bus.log.back().kind == 'w' && bus.log.back().reg == 0x3d && bus.log.back().value == 0);
  CHECK(enc.set_power(true, Nv30TvConnector::Composite) == Nv30Status::Unsupported);   // no mode yet

  // Detection: S-Video loaded.
  dev.unloaded = 0x02;   // CVBS not loaded
  dev.regs[0x0e] = 0x09;
  dev.regs[0x06] = 0x51;
  bus.log.clear();
  CHECK(enc.detect(&c) == Nv30Status::Ok);
  CHECK(c == Nv30TvConnector::SVideo);
  const std::vector<std::pair<uint8_t, uint8_t>> sense = {{0x0e, 0x0b}, {0x06, 0x40}, {0x10, 0x01}, {0x10, 0x00},
                                                          {0x06, 0x51}, {0x0e, 0x09}, {0x10, 0x0e}};   // 0x10 back as read (the old latch)
  CHECK(bus.writes(0x75) == sense);
  CHECK(dev.regs[0x0e] == 0x09 && dev.regs[0x06] == 0x51);
  dev.unloaded = 0x0e;
  CHECK(enc.detect(&c) == Nv30Status::Ok && c == Nv30TvConnector::Unknown);
  dev.unloaded = 0x00;
  CHECK(enc.detect(&c) == Nv30Status::Ok && c == Nv30TvConnector::Scart);
  // A failure in the middle still restores the three registers.
  FakeI2cBus fb;
  fb.add_ch7006();
  Nv30Ch7006 fe(fb);
  CHECK(fe.probe() == Nv30Status::Ok);
  fb.devices[0x75].regs[0x0e] = 0x0c;
  fb.log.clear();
  fb.fail_after = 4;   // three reads, the 0x0e write, then the 0x06 write fails
  CHECK(fe.detect(&c) == Nv30Status::NoDevice);
  size_t restores = 0;
  for (size_t i = 5; i < fb.log.size(); ++i) restores += fb.log[i].kind == 'w';
  CHECK(restores == 3);

  // Mode set: the load order of step 14 and the computed image.
  Nv30Ch7006HeadMode head;
  CHECK(nv30_ch7006_head_mode(kNv30Ch7006ModeList[14], &head) == Nv30Status::Ok);
  Nv30Ch7006Settings settings;
  bus.log.clear();
  CHECK(enc.mode_set(head, settings, Nv30TvConnector::Composite, true) == Nv30Status::Ok);
  Nv30Ch7006State expected;
  CHECK(nv30_ch7006_compute(kNv30Ch7006ModeList[14], settings, Nv30TvConnector::Composite, true, 0x1e, 0x2a, &expected) == Nv30Status::Ok);
  const auto writes = bus.writes(0x75);
  CHECK(writes.size() == sizeof(kNv30Ch7006RegisterOrder));
  for (size_t i = 0; i < writes.size() && i < sizeof(kNv30Ch7006RegisterOrder); ++i) {
    CHECK(writes[i].first == kNv30Ch7006RegisterOrder[i]);
    CHECK(writes[i].second == expected.regs[kNv30Ch7006RegisterOrder[i]]);
  }
  CHECK(writes.front().first == 0x0e && writes.back().first == 0x21);
  CHECK((dev.regs[0x20] & 0x10) == 0x10);   // PLLCAP set on the saved supply bits
  // A mode outside the list is refused, nothing written.
  bus.log.clear();
  Nv30Ch7006HeadMode other = head;
  other.htotal = 800;
  CHECK(enc.mode_set(other, settings, Nv30TvConnector::Composite, true) == Nv30Status::BadArgument);
  CHECK(bus.log.empty());
  // DPMS.
  CHECK(enc.set_power(false, Nv30TvConnector::Composite) == Nv30Status::Ok);
  CHECK(dev.regs[0x0e] == 0x0c && enc.current().regs[0x0e] == 0x0c);
  // Resume: 0x3d then the whole image again.
  dev.regs.fill(0);
  dev.regs[0x25] = 0x2a;
  bus.log.clear();
  CHECK(enc.resume() == Nv30Status::Ok);
  CHECK(bus.log.front().reg == 0x3d && bus.log.size() == 1 + sizeof(kNv30Ch7006RegisterOrder));
  CHECK(dev.regs[0x0e] == 0x0c && dev.regs[0x15] == 9);
  // Restore: the saved VBIOS image in the same order.
  bus.log.clear();
  CHECK(enc.restore() == Nv30Status::Ok);
  CHECK(dev.regs[0x20] == 0x1e && dev.regs[0x00] == 0x6a && dev.regs[0x01] == 0x36);
  CHECK(bus.writes(0x75).size() == sizeof(kNv30Ch7006RegisterOrder));

  // A bus failing at every transfer of the mode set: an error, and no stale "programmed" state for resume.
  for (int64_t n = 0; n < static_cast<int64_t>(sizeof(kNv30Ch7006RegisterOrder)); ++n) {
    FakeI2cBus f;
    f.add_ch7006();
    Nv30Ch7006 e(f);
    CHECK(e.probe() == Nv30Status::Ok);
    f.fail_after = n;
    CHECK(e.mode_set(head, settings, Nv30TvConnector::Composite, true) == Nv30Status::NoDevice);
    CHECK(e.set_power(true, Nv30TvConnector::Composite) == Nv30Status::Unsupported);
    f.fail_after = -1;
    f.log.clear();
    CHECK(e.resume() == Nv30Status::Ok && f.log.size() == 1);
  }
  // A failing probe at every index.
  for (int64_t n = 0; n < 30; ++n) {
    FakeI2cBus f;
    f.add_ch7006();
    f.fail_after = n;
    Nv30Ch7006 e(f);
    CHECK(e.probe() == Nv30Status::NoDevice);
    CHECK(!e.present());
  }
}

}  // namespace

int main() {
  sil164_address();
  sil164_probe();
  sil164_program();
  ch7006_pll();
  ch7006_levels();
  ch7006_norms_and_modes();
  ch7006_position();
  ch7006_image();
  ch7006_detect_decode();
  ch7006_device();
  return nv30test::report("Nv30I2cDevicesTest");
}
