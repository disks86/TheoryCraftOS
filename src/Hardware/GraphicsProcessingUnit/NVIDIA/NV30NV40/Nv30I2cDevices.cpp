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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30I2cDevices.hpp"

namespace hardware::nv_nv30 {

using nv_vbios::NvVbiosI2cStatus;

// ---- SiI 164 ----

namespace {

namespace sil {
constexpr uint8_t kVendorLo = 0x00, kVendorHi = 0x01, kDeviceLo = 0x02, kDeviceHi = 0x03;
constexpr uint8_t kControl0 = 0x08, kDetect = 0x09, kControl1 = 0x0a, kControl2 = 0x0c, kDualLink = 0x0d, kPllZone = 0x0e;
constexpr uint16_t kVendor = 0x0001, kDevice = 0x0006;
constexpr uint8_t kAlternateField = 7;   // DCB slave-address field / external link type 7
}  // namespace sil

}  // namespace

uint8_t nv30_sil164_address(const nv_vbios::NvVbiosDcbOutput& output, uint8_t dcb_version) {
  // DCB 4.0 replaced the 3-bit slave-address field by the external link type: 7 = SiI 164 at the alternate address, 1 = the usual one.
  const uint8_t field = dcb_version >= 0x40 ? output.extdev : output.tmds_slave;
  return field == sil::kAlternateField ? kNv30Sil164AlternateAddress : kNv30Sil164Address;
}

Nv30Status Nv30Sil164::probe() {
  present_ = false;
  partner_ = false;
  uint8_t id[4] = {};
  constexpr uint8_t kIdRegs[4] = {sil::kVendorLo, sil::kVendorHi, sil::kDeviceLo, sil::kDeviceHi};
  for (uint32_t i = 0; i < 4; ++i) {
    const Nv30Status s = nv30_from_i2c(bus_.read_byte(address_, kIdRegs[i], &id[i]));
    if (s != Nv30Status::Ok) [[unlikely]] {
      return s;
    }
  }
  const uint16_t vendor = static_cast<uint16_t>(id[1] << 8 | id[0]);
  const uint16_t device = static_cast<uint16_t>(id[3] << 8 | id[2]);
  if (vendor != sil::kVendor || device != sil::kDevice) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  // The partner has no DCB entry: it is assumed present when its address is acknowledged.
  const NvVbiosI2cStatus partner = bus_.probe(kNv30Sil164PartnerAddress);
  if (partner != NvVbiosI2cStatus::Ok && partner != NvVbiosI2cStatus::Nack) [[unlikely]] {
    return nv30_from_i2c(partner);
  }
  partner_ = partner == NvVbiosI2cStatus::Ok;
  present_ = true;
  return Nv30Status::Ok;
}

Nv30Status Nv30Sil164::check_clock(uint32_t khz) const {
  if (khz < kNv30Sil164MinKhz || khz > max_clock_khz()) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return Nv30Status::Ok;
}

Nv30Status Nv30Sil164::write_settings(uint8_t address, uint32_t clock_khz) {
  const uint8_t dual = clock_khz > kNv30Sil164SingleLinkMaxKhz ? kDualLink : 0;
  const uint8_t writes[6][2] = {{sil::kControl0, kControl0}, {sil::kDetect, kDetect},   {sil::kControl1, kControl1},
                                {sil::kControl2, kControl2}, {sil::kPllZone, kPllZone}, {sil::kDualLink, dual}};
  for (const auto& w : writes) {
    const Nv30Status s = nv30_from_i2c(bus_.write_byte(address, w[0], w[1]));
    if (s != Nv30Status::Ok) [[unlikely]] {
      return s;
    }
  }
  return Nv30Status::Ok;
}

Nv30Status Nv30Sil164::set_power(uint8_t address, bool on) {
  uint8_t control = 0;
  Nv30Status s = nv30_from_i2c(bus_.read_byte(address, sil::kControl0, &control));
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  control = static_cast<uint8_t>(on ? control | kPowerOn : control & ~kPowerOn);
  return nv30_from_i2c(bus_.write_byte(address, sil::kControl0, control));
}

Nv30Status Nv30Sil164::program(uint32_t clock_khz) {
  if (!present_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  Nv30Status s = check_clock(clock_khz);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  s = write_settings(address_, clock_khz);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  if (partner_) {
    s = write_settings(kNv30Sil164PartnerAddress, clock_khz);
    if (s != Nv30Status::Ok) [[unlikely]] {
      return s;
    }
  }
  s = set_power(address_, true);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  if (partner_) {
    // The second link carries half the pixels only above the single-link limit.
    s = set_power(kNv30Sil164PartnerAddress, clock_khz > kNv30Sil164SingleLinkMaxKhz);
  }
  return s;
}

// ---- CH7006 ----

namespace {

// Section 12 "Norms" and step 9 / 13 constants.
constexpr Nv30Ch7006NormInfo kNorms[kNv30Ch7006Norms] = {
    {"PAL", 0, true, 300, 625, 576, 810, 0},     {"PAL-M", 2, false, 339, 525, 480, 660, 16}, {"PAL-N", 0, true, 339, 625, 576, 810, 0},
    {"PAL-Nc", 0, true, 300, 625, 576, 810, 0},  {"PAL-60", 2, false, 300, 525, 480, 660, 16}, {"NTSC-M", 1, false, 339, 525, 480, 660, 0},
    {"NTSC-J", 3, false, 286, 525, 480, 660, 0},
};

constexpr uint16_t kGain71 = 71, kGain76 = 76;
constexpr uint16_t kGain76Below = 339;   // black levels below 0.339 take the 76 uA DAC gain
constexpr uint32_t kBlackLevelScale = 26625;
constexpr int32_t kBlackMin = 90, kBlackMax = 208;
constexpr uint32_t kSyncAfterInput = 16, kSyncWidth = 64, kVsyncAfter = 10, kVsyncWidth = 16;
constexpr uint32_t kMaxSav = 511, kMaxPosition = 511;
constexpr uint32_t kFrames[5][2] = {{512, 384}, {720, 400}, {640, 400}, {640, 480}, {800, 600}};

constexpr bool norm_valid(Nv30Ch7006Norm norm) { return static_cast<uint32_t>(norm) < kNv30Ch7006Norms; }

}  // namespace

const Nv30Ch7006NormInfo& nv30_ch7006_norm(Nv30Ch7006Norm norm) {
  return kNorms[norm_valid(norm) ? static_cast<uint32_t>(norm) : 0u];
}

Nv30Status nv30_ch7006_check_settings(const Nv30Ch7006Settings& s) {
  const bool bad = !norm_valid(s.norm) | (s.scale > 2) | (s.flicker > 100) | (s.contrast > 100) | (s.brightness > 100) |
                   (s.hmargin > 100) | (s.vmargin > 100);
  if (bad) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return Nv30Status::Ok;
}

bool nv30_ch7006_input_frame(uint8_t input_resolution, uint16_t* width, uint16_t* height) {
  if (input_resolution >= 5) [[unlikely]] {
    return false;
  }
  *width = static_cast<uint16_t>(kFrames[input_resolution][0]);
  *height = static_cast<uint16_t>(kFrames[input_resolution][1]);
  return true;
}

Nv30Status nv30_ch7006_head_mode(const Nv30Ch7006ModeRow& row, Nv30Ch7006HeadMode* out) {
  uint16_t in_w = 0, in_h = 0;
  if (!nv30_ch7006_input_frame(row.input_resolution, &in_w, &in_h)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  Nv30Ch7006HeadMode m;
  m.clock_khz = row.clock_khz;
  m.hdisplay = row.width;
  m.hsync_start = static_cast<uint16_t>(in_w + kSyncAfterInput);
  m.hsync_end = static_cast<uint16_t>(m.hsync_start + kSyncWidth);
  m.htotal = row.htotal;
  m.vdisplay = row.height;
  m.vsync_start = static_cast<uint16_t>(row.height + kVsyncAfter);
  m.vsync_end = static_cast<uint16_t>(m.vsync_start + kVsyncWidth);
  m.vtotal = row.vtotal;
  m.positive_sync = row.positive_sync;
  *out = m;
  return Nv30Status::Ok;
}

bool nv30_ch7006_mode_offered(const Nv30Ch7006ModeRow& row, Nv30Ch7006Norm norm, uint8_t scale) {
  return norm_valid(norm) && scale <= 2 && row.pal_family == nv30_ch7006_norm(norm).pal_like && ((row.scale_mask >> scale) & 1u) != 0;
}

const Nv30Ch7006ModeRow* nv30_ch7006_find_mode(Nv30Ch7006Norm norm, uint32_t clock_khz, uint16_t hdisplay, uint16_t vdisplay, uint16_t htotal,
                                               uint16_t vtotal) {
  if (!norm_valid(norm)) [[unlikely]] {
    return nullptr;
  }
  const bool pal = nv30_ch7006_norm(norm).pal_like;
  for (const Nv30Ch7006ModeRow& row : kNv30Ch7006ModeList) {
    const bool match = (row.pal_family == pal) & (row.clock_khz == clock_khz) & (row.width == hdisplay) & (row.height == vdisplay) &
                       (row.htotal == htotal) & (row.vtotal == vtotal);
    if (match) return &row;
  }
  return nullptr;
}

uint32_t nv30_ch7006_fsci(const Nv30Ch7006ModeRow& row, Nv30Ch7006Norm norm) {
  switch (norm) {
    case Nv30Ch7006Norm::NtscM:
    case Nv30Ch7006Norm::NtscJ: return row.pal_family ? 0u : row.fsci_ntsc;
    case Nv30Ch7006Norm::PalM: return row.pal_family ? 0u : row.fsci_pal_m;
    case Nv30Ch7006Norm::Pal60: return row.pal_family ? 0u : row.fsci_pal;
    case Nv30Ch7006Norm::Pal:
    case Nv30Ch7006Norm::PalN: return row.pal_family ? row.fsci_pal : 0u;
    case Nv30Ch7006Norm::PalNc: return row.pal_family ? row.fsci_pal_nc : 0u;
  }
  return 0;
}

Nv30Status nv30_ch7006_pll(uint32_t clock_khz, uint16_t* n_out, uint16_t* m_out) {
  if (clock_khz == 0) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  // Every pair, N outer and M inner, keeping the first with the smallest distance (a later pair must be strictly nearer).
  uint32_t best_n = 0, best_m = 0, best_distance = UINT32_MAX;
  for (uint32_t n = 0; n <= kNv30Ch7006MaxN; ++n) {
    for (uint32_t m = 0; m <= kNv30Ch7006MaxM; ++m) {
      const uint32_t freq = kNv30Ch7006CrystalKhz * (n + 2) / (m + 2);
      const uint32_t distance = freq > clock_khz ? freq - clock_khz : clock_khz - freq;
      const bool better = distance < best_distance;
      best_n = better ? n : best_n;
      best_m = better ? m : best_m;
      best_distance = better ? distance : best_distance;
    }
  }
  *n_out = static_cast<uint16_t>(best_n);
  *m_out = static_cast<uint16_t>(best_m);
  return Nv30Status::Ok;
}

uint8_t nv30_ch7006_black_level(Nv30Ch7006Norm norm, uint8_t brightness) {
  const Nv30Ch7006NormInfo& info = nv30_ch7006_norm(norm);
  const uint32_t gain = info.black_level_milli < kGain76Below ? kGain76 : kGain71;
  const int32_t bl = static_cast<int32_t>((info.black_level_milli * kBlackLevelScale + 500u) / 1000u / gain);
  const int32_t b = brightness > 100 ? 100 : brightness;
  const int32_t value = bl + (b < 50 ? bl - kBlackMin : kBlackMax - bl) * (b - 50) / 50;
  return static_cast<uint8_t>(value);
}

void nv30_ch7006_position(const Nv30Ch7006ModeRow& row, Nv30Ch7006Norm norm, uint8_t hmargin, uint8_t vmargin, uint16_t* hpos, uint16_t* vpos) {
  const Nv30Ch7006NormInfo& info = nv30_ch7006_norm(norm);
  uint16_t in_w = 0, in_h = 0;
  if (!nv30_ch7006_input_frame(row.input_resolution, &in_w, &in_h) || row.vtotal == 0) [[unlikely]] {
    *hpos = 0;
    *vpos = 0;
    return;
  }
  const int64_t h = hmargin > 100 ? 100 : hmargin, v = vmargin > 100 ? 100 : vmargin;
  // 32.32 fixed point: scale = norm vtotal / mode vtotal, aspect = input width / input height (both truncated), round = + 2^31 >> 32.
  constexpr int64_t kOne = int64_t{1} << 32, kHalf = int64_t{1} << 31;
  const int64_t scale = (int64_t{info.vtotal} << 32) / row.vtotal;
  const int64_t aspect = (int64_t{in_w} << 32) / in_h;
  const int64_t span = int64_t{info.hvirtual} * aspect - int64_t{row.width} * scale;
  int64_t hp = ((span * h * row.vtotal + kHalf) / kOne) / info.vtotal / 100 / 4;
  const int64_t scaled_height = (int64_t{row.height} * scale + kHalf) / kOne;
  int64_t vp_lines = int64_t{info.vdisplay} - scaled_height + info.voffset;
  vp_lines = vp_lines < 0 ? 0 : vp_lines;
  int64_t vp = vp_lines * v / 100 / 2;
  // Every mode of the list gives values inside the 9-bit fields (checked by the host test); the clamp only guards the register width.
  hp = hp < 0 ? 0 : hp > int64_t{kMaxPosition} ? int64_t{kMaxPosition} : hp;
  vp = vp > int64_t{kMaxPosition} ? int64_t{kMaxPosition} : vp;
  *hpos = static_cast<uint16_t>(hp);
  *vpos = static_cast<uint16_t>(vp);
}

uint8_t nv30_ch7006_power(bool on, Nv30TvConnector connector, uint8_t version_id) {
  using namespace ch7006;
  if (!on) {
    return static_cast<uint8_t>(kPowerNotReset | (version_id >= 0x20 ? kPdFullPowerOff : kPdPowerOff));
  }
  switch (connector) {
    case Nv30TvConnector::Composite: return kPowerNotReset | kPdSvideoOff;
    case Nv30TvConnector::Scart: return kPowerNotReset | kPowerScart | kPdNormal;
    case Nv30TvConnector::SVideo:
    case Nv30TvConnector::Unknown:
    case Nv30TvConnector::Component: break;   // S-Video: composite DAC off; no connector known: Linux leaves level 0 as well
  }
  return kPowerNotReset | kPdCvbsOff;
}

Nv30Status nv30_ch7006_compute(const Nv30Ch7006ModeRow& row, const Nv30Ch7006Settings& settings, Nv30TvConnector connector, bool on,
                               uint8_t pll_control, uint8_t version_id, Nv30Ch7006State* out) {
  using namespace ch7006;
  Nv30Status s = nv30_ch7006_check_settings(settings);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  if (connector == Nv30TvConnector::Component) [[unlikely]] {
    return Nv30Status::BadArgument;   // the CH7006 has no component output
  }
  const Nv30Ch7006NormInfo& info = nv30_ch7006_norm(settings.norm);
  if (row.pal_family != info.pal_like || row.input_resolution >= 5 || row.scaling > 5) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  Nv30Ch7006HeadMode head;
  s = nv30_ch7006_head_mode(row, &head);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  uint16_t n = 0, m = 0;
  s = nv30_ch7006_pll(row.clock_khz, &n, &m);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  const uint32_t sav = (uint32_t{head.htotal} & ~7u) - (uint32_t{head.hsync_start} & ~7u);
  if (head.htotal < head.hsync_start || sav > kMaxSav) [[unlikely]] {
    return Nv30Status::BadArgument;
  }

  Nv30Ch7006State st;
  uint8_t* r = st.regs;
  r[kDispMode] = static_cast<uint8_t>(row.input_resolution << 5 | info.output_standard << 3 | row.scaling);
  const int32_t flicker = nv30_interpolate(0, 2, 3, settings.flicker);
  r[kFlicker] = static_cast<uint8_t>(flicker << 4 | flicker << 2 | 1);
  r[kBandwidth] = 0;
  r[kInputFormat] = static_cast<uint8_t>(kInputFormatI | (info.black_level_milli < kGain76Below ? kDacGain76 : 0));
  r[kClockMode] = kClockModeNvidia;
  r[kStartActive] = static_cast<uint8_t>(sav & 0xffu);
  uint16_t hpos = 0, vpos = 0;
  nv30_ch7006_position(row, settings.norm, settings.hmargin, settings.vmargin, &hpos, &vpos);
  r[kPositionOverflow] = static_cast<uint8_t>(((sav >> 8) & 1u) << 2 | ((hpos >> 8) & 1u) << 1 | ((vpos >> 8) & 1u));
  r[kBlackLevel] = nv30_ch7006_black_level(settings.norm, settings.brightness);
  r[kHpos] = static_cast<uint8_t>(hpos & 0xffu);
  r[kVpos] = static_cast<uint8_t>(vpos & 0xffu);
  r[kInputSync] = static_cast<uint8_t>(head.positive_sync ? 0x03 : 0x00);   // bit 1 VSP, bit 0 HSP; GPU-driven separate syncs
  r[kPower] = nv30_ch7006_power(on, connector, version_id);
  r[kDetect] = 0;
  r[kContrast] = static_cast<uint8_t>(nv30_interpolate(0, 5, 7, settings.contrast));
  r[kPllOverflow] = static_cast<uint8_t>(((m >> 8) & 1u) | ((n >> 8) & 3u) << 1);
  r[kPllM] = static_cast<uint8_t>(m & 0xffu);
  r[kPllN] = static_cast<uint8_t>(n & 0xffu);
  r[kBufferedClock] = 0;
  const uint32_t fsci = nv30_ch7006_fsci(row, settings.norm);
  for (uint32_t i = 0; i < 8; ++i) r[kSubcarrier0 + i] = static_cast<uint8_t>((fsci >> (28 - 4 * i)) & 0xfu);
  r[0x1b] |= kPout33V;   // P-OUT at 3.3 V; 0x1c bit 4 (DS input) stays clear
  r[kPllControl] = static_cast<uint8_t>((pll_control & ~kPllCap) | (n < 108 ? kPllCap : 0));
  r[kCalcSubcarrier] = 0;   // ACIV off with the locked subcarrier
  *out = st;
  return Nv30Status::Ok;
}

Nv30TvConnector nv30_ch7006_decode_detect(uint8_t detect) {
  const uint32_t unloaded = (detect >> 1) & 7u;   // bit 2 Y, bit 1 C, bit 0 CVBS (1 = not loaded)
  if (unloaded == 0) return Nv30TvConnector::Scart;
  if ((unloaded & 6u) == 0) return Nv30TvConnector::SVideo;
  if ((unloaded & 1u) == 0) return Nv30TvConnector::Composite;
  return Nv30TvConnector::Unknown;
}

Nv30Status Nv30Ch7006::read(uint8_t reg, uint8_t* value) { return nv30_from_i2c(bus_.read_byte(kNv30Ch7006Address, reg, value)); }

Nv30Status Nv30Ch7006::write(uint8_t reg, uint8_t value) { return nv30_from_i2c(bus_.write_byte(kNv30Ch7006Address, reg, value)); }

Nv30Status Nv30Ch7006::load(const Nv30Ch7006State& state) {
  for (uint8_t reg : kNv30Ch7006RegisterOrder) {
    const Nv30Status s = write(reg, state.regs[reg]);
    if (s != Nv30Status::Ok) [[unlikely]] {
      return s;
    }
  }
  return Nv30Status::Ok;
}

Nv30Status Nv30Ch7006::probe() {
  present_ = false;
  mode_set_ = false;
  uint8_t version = 0;
  Nv30Status s = read(ch7006::kVersion, &version);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  Nv30Ch7006State saved;
  for (uint8_t reg : kNv30Ch7006RegisterOrder) {
    s = read(reg, &saved.regs[reg]);
    if (s != Nv30Status::Ok) [[unlikely]] {
      return s;
    }
  }
  // Register 0x01 reads back with bits 3:2 and 1:0 swapped relative to how it is written.
  const uint8_t ff = saved.regs[ch7006::kFlicker];
  saved.regs[ch7006::kFlicker] = static_cast<uint8_t>((ff & 0xf0u) | (ff & 0x3u) << 2 | ((ff >> 2) & 0x3u));
  s = write(ch7006::kUndocumented3d, 0);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  saved_ = saved;
  version_ = version;
  present_ = true;
  return Nv30Status::Ok;
}

Nv30Status Nv30Ch7006::detect(Nv30TvConnector* out) {
  using namespace ch7006;
  if (!present_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  uint8_t detect = 0, power = 0, clock = 0;
  Nv30Status s = read(kDetect, &detect);
  if (s == Nv30Status::Ok) s = read(kPower, &power);
  if (s == Nv30Status::Ok) s = read(kClockMode, &clock);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  uint8_t sense = 0;
  s = write(kPower, kPowerNotReset | kPdNormal);
  if (s == Nv30Status::Ok) s = write(kClockMode, 0x40);   // master clock
  if (s == Nv30Status::Ok) s = write(kDetect, 1);         // sense current on
  if (s == Nv30Status::Ok) s = write(kDetect, 0);         // the 1-to-0 edge compares
  if (s == Nv30Status::Ok) s = read(kDetect, &sense);
  // Restore whatever happened, keeping the first failure.
  const Nv30Status r1 = write(kClockMode, clock);
  const Nv30Status r2 = write(kPower, power);
  const Nv30Status r3 = write(kDetect, detect);
  if (s == Nv30Status::Ok) s = r1 != Nv30Status::Ok ? r1 : r2 != Nv30Status::Ok ? r2 : r3;
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  *out = nv30_ch7006_decode_detect(sense);
  return Nv30Status::Ok;
}

Nv30Status Nv30Ch7006::mode_set(const Nv30Ch7006HeadMode& mode, const Nv30Ch7006Settings& settings, Nv30TvConnector connector, bool on) {
  if (!present_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  const Nv30Ch7006ModeRow* row =
      nv30_ch7006_find_mode(settings.norm, mode.clock_khz, mode.hdisplay, mode.vdisplay, mode.htotal, mode.vtotal);
  if (row == nullptr) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  Nv30Ch7006State state;
  Nv30Status s = nv30_ch7006_compute(*row, settings, connector, on, saved_.regs[ch7006::kPllControl], version_, &state);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  s = load(state);
  if (s != Nv30Status::Ok) [[unlikely]] {
    mode_set_ = false;   // the chip holds a part of the image: resume must not take it for programmed
    return s;
  }
  current_ = state;
  mode_set_ = true;
  return Nv30Status::Ok;
}

Nv30Status Nv30Ch7006::set_power(bool on, Nv30TvConnector connector) {
  if (!present_ || !mode_set_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  const uint8_t power = nv30_ch7006_power(on, connector, version_);
  const Nv30Status s = write(ch7006::kPower, power);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  current_.regs[ch7006::kPower] = power;
  return Nv30Status::Ok;
}

Nv30Status Nv30Ch7006::resume() {
  if (!present_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  const Nv30Status s = write(ch7006::kUndocumented3d, 0);
  if (s != Nv30Status::Ok || !mode_set_) {
    return s;
  }
  return load(current_);
}

Nv30Status Nv30Ch7006::restore() {
  if (!present_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  return load(saved_);
}

}  // namespace hardware::nv_nv30
