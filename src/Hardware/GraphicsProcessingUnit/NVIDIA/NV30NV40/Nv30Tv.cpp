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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Tv.hpp"

namespace hardware::nv_nv30 {

using nv_evo::NvEvoNv04HeadState;
using nv_evo::NvEvoNv04Mode;
using nv_evo::NvEvoStatus;
using namespace tvreg;

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kPowerCtrl2LoadMask = 0xd7ffffffu, kPowerCtrl4LoadBits = 0x30u;
constexpr uint32_t kDacClkLoadKeep = 0xfffffeceu;   // bits 0, 4, 5 and 8 replaced
constexpr uint32_t kDacClkCurieTv = 0x1au << 16;
constexpr uint8_t kCr1a = 0x1a, kCr33 = 0x33, kCr49 = 0x49, kCr53 = 0x53, kCr54 = 0x54;
constexpr uint8_t kCr33RoutingBits = 0x3b, kCr49TvBind = 0x10, kCr1aHsyncInhibit = 0x80;
// FP register indexes inside a group of seven.
constexpr uint32_t kFpDisplayEnd = 0, kFpTotal = 1, kFpCrtc = 2, kFpSyncStart = 3, kFpSyncEnd = 4, kFpValidStart = 5, kFpValidEnd = 6;

constexpr bool offset_ok(uint32_t dac_offset) { return dac_offset == 0 || dac_offset == kSecondDac; }

constexpr const char* kStandardNames[kNv30TvStandards] = {"PAL",    "PAL-M",  "PAL-N",  "PAL-Nc", "NTSC-M", "NTSC-J",
                                                          "hd480i", "hd576i", "hd480p", "hd576p", "hd720p", "hd1080i"};

const Nv30TvSdStandardRow& sd_row(Nv30TvStandard s) { return kNv30TvSd[static_cast<uint32_t>(s) % kNv30TvSdStandards]; }
const Nv30TvHdStandardRow& hd_row(Nv30TvStandard s) {
  return kNv30TvHd[(static_cast<uint32_t>(s) - static_cast<uint32_t>(Nv30TvStandard::Hd480p)) % kNv30TvHdStandards];
}
constexpr bool standard_valid(Nv30TvStandard s) { return static_cast<uint32_t>(s) < kNv30TvStandards; }
constexpr bool component_standard(Nv30TvStandard s) {
  return s == Nv30TvStandard::Hd480i || s == Nv30TvStandard::Hd576i || nv30_tv_is_ctv(s);
}

}  // namespace

const char* nv30_tv_standard_name(Nv30TvStandard s) { return standard_valid(s) ? kStandardNames[static_cast<uint32_t>(s)] : "unknown"; }

Nv30Status nv30_dac_offset(uint8_t or_mask, uint32_t* offset) {
  if (or_mask == 0x1) {
    *offset = 0;
    return Nv30Status::Ok;
  }
  if (or_mask == 0x4) {
    *offset = kSecondDac;
    return Nv30Status::Ok;
  }
  return Nv30Status::BadArgument;
}

Nv30TvConnector nv30_tv_connector_of_pins(uint8_t pins, bool component_output) {
  switch (pins & 0xeu) {
    case 0x2:
    case 0x4: return Nv30TvConnector::Composite;
    case 0xc: return Nv30TvConnector::SVideo;
    case 0xe: return component_output ? Nv30TvConnector::Component : Nv30TvConnector::Scart;
    default: return Nv30TvConnector::Unknown;
  }
}

// ---- Load detection ----

void Nv30DacLoad::save_gpios(bool had[2], bool was[2]) {
  constexpr uint8_t kFunctions[2] = {kNv30GpioTvDac0, kNv30GpioTvDac1};
  for (uint32_t i = 0; i < 2; ++i) {
    had[i] = gpio_ != nullptr && gpio_->get(kFunctions[i], &was[i]) == Nv30Status::Ok;
  }
}

Nv30Status Nv30DacLoad::drive_gpios(const bool had[2], bool value) {
  constexpr uint8_t kFunctions[2] = {kNv30GpioTvDac0, kNv30GpioTvDac1};
  Nv30Status first = Nv30Status::Ok;
  for (uint32_t i = 0; i < 2; ++i) {
    if (!had[i]) continue;
    const Nv30Status s = gpio_->set(kFunctions[i], value);
    if (s != Nv30Status::Ok && first == Nv30Status::Ok) [[unlikely]] {
      first = s;
    }
  }
  return first;
}

Nv30Status Nv30DacLoad::restore_gpios(const bool had[2], const bool was[2]) {
  constexpr uint8_t kFunctions[2] = {kNv30GpioTvDac0, kNv30GpioTvDac1};
  Nv30Status first = Nv30Status::Ok;
  for (uint32_t i = 0; i < 2; ++i) {
    if (!had[i]) continue;
    const Nv30Status s = gpio_->set(kFunctions[i], was[i]);
    if (s != Nv30Status::Ok && first == Nv30Status::Ok) [[unlikely]] {
      first = s;
    }
  }
  return first;
}

Nv30Status Nv30DacLoad::sample(uint32_t dac_offset, bool tv, uint32_t test_value, uint32_t* out) {
  if (!offset_ok(dac_offset)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  driver::IRegisterSpace& r = vga_.bar0();
  driver::ITimeSource& time = vga_.time();
  const uint32_t tc = kTestControl + dac_offset, dc = kDacClk + dac_offset;
  // Step 1: power the DAC, open the DAC power bits, the TV-DAC lines.
  const uint32_t dac_test = r.read32(tc);
  if (dac_test == kAllOnes) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  r.write32(tc, dac_test & ~kTestDacPowerDown);
  const uint32_t power2 = r.read32(kPowerCtrl2);
  r.write32(kPowerCtrl2, power2 & kPowerCtrl2LoadMask);
  uint32_t power4 = 0;
  if (dac_offset != 0) {
    power4 = r.read32(kPowerCtrl4);
    r.write32(kPowerCtrl4, power4 & ~kPowerCtrl4LoadBits);
  }
  bool had[2] = {false, false}, was[2] = {false, false};
  save_gpios(had, was);
  Nv30Status gpio_status = drive_gpios(had, tv);
  time.delay_us(kGpioSettleUs);
  // Step 2: route the DAC; a head whose syncs both run (CR1A bits 7:6 clear) is in use, so the other one takes the test.
  const uint32_t dacclk = r.read32(dc);
  uint32_t head = vga_.config().two_heads() ? (dacclk >> 8) & 1u : 0u;
  if (vga_.config().two_heads() && (vga_.crtc(head, kCr1a) & 0xc0u) == 0) head ^= 1u;
  uint32_t route = (dacclk & kDacClkLoadKeep) | head << 8;
  if (chip_.curie) route = (route & ~kDacClkCurieTv) | (tv ? kDacClkCurieTv : 0u);
  r.write32(dc, route);
  time.delay_us(kRouteSettleUs);
  r.write32(dc, route | 1u);
  // Step 3: the test point on the head.
  const uint32_t ht = kTestControl + head * kHeadStride, hp = kTestPointData + head * kHeadStride;
  r.write32(hp, 0x80000000u | (test_value & 0x3fffffffu));
  r.write32(ht, r.read32(ht) | kTestTpInsEn);
  time.delay_us(kSampleSettleUs);
  // Step 4: two reads ANDed filter residual current.
  const uint32_t first = r.read32(tc);
  const uint32_t value = first & r.read32(tc);
  // Step 5: restore.
  r.write32(ht, r.read32(ht) & ~kTestTpInsEn);
  r.write32(hp, 0);
  r.write32(dc, dacclk);
  r.write32(tc, dac_test);
  if (dac_offset != 0) r.write32(kPowerCtrl4, power4);
  r.write32(kPowerCtrl2, power2);
  const Nv30Status restored = restore_gpios(had, was);
  if (first == kAllOnes) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  // A TV-DAC line that could not be driven makes the sample meaningless.
  if (gpio_status == Nv30Status::Ok) gpio_status = restored;
  if (gpio_status != Nv30Status::Ok) [[unlikely]] {
    return gpio_status;
  }
  *out = value;
  return Nv30Status::Ok;
}

Nv30Status Nv30DacLoad::detect_analog(uint32_t dac_offset, uint32_t vbios_value, bool* present) {
  uint32_t s = 0;
  const Nv30Status status = sample(dac_offset, false, vbios_value != 0 ? vbios_value : kVgaTestValue, &s);
  if (status != Nv30Status::Ok) [[unlikely]] {
    return status;
  }
  *present = (s & kTestSenseAllHigh) != 0;
  return Nv30Status::Ok;
}

Nv30Status Nv30DacLoad::sample_nv42(uint32_t dac_offset, uint32_t test_value, uint32_t* out) {
  if (!offset_ok(dac_offset)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  driver::IRegisterSpace& r = vga_.bar0();
  driver::ITimeSource& time = vga_.time();
  const uint32_t tc = kTestControl + dac_offset, dc = kDacClk + dac_offset;
  const uint32_t dacclk = r.read32(dc);
  if (dacclk == kAllOnes) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  const uint32_t ho = ((dacclk >> 8) & 1u) * kHeadStride;
  const uint32_t fp_htotal = kFpHoriz + 4 * kFpTotal + ho, fp_hss = kFpHoriz + 4 * kFpSyncStart + ho, fp_hse = kFpHoriz + 4 * kFpSyncEnd + ho;
  const uint32_t fp_tg = kFpTgControl + ho, c1c = kCtv + 0x1c + ho, c14 = kCtv + 0x14 + ho, c6c = kCtv + 0x6c + ho;
  // Step 2: save.
  bool had[2] = {false, false}, was[2] = {false, false};
  save_gpios(had, was);
  const uint32_t s_htotal = r.read32(fp_htotal), s_hss = r.read32(fp_hss), s_hse = r.read32(fp_hse), s_tg = r.read32(fp_tg);
  const uint32_t s_test = r.read32(tc);
  const uint32_t s_c1c = r.read32(c1c), s_c14 = r.read32(c14), s_c6c = r.read32(c6c);
  // Step 3: a fixed flat-panel timing on the head, the comparator test off.
  Nv30Status gpio_status = drive_gpios(had, true);
  r.write32(fp_htotal, 1343);
  r.write32(fp_hss, 1047);
  r.write32(fp_hse, 1183);
  r.write32(fp_tg, kFpTgDispenPos | kFpTgWidth12 | kFpTgReadProg | kFpTgHsyncPos | kFpTgVsyncPos);
  r.write32(tc, 0);
  // Step 4: the DAC on the CTV path.
  r.write32(dc, (dacclk & ~0xffu) | 0x22u);
  time.delay_us(kRouteSettleUs);
  r.write32(dc, (dacclk & ~0xffu) | 0x21u);
  // Step 5 and 6: the green level first (pin 0x4), then the red/blue level (the other pins).
  r.write32(c1c, 1u << 20);
  r.write32(c14, 4u << 16);
  r.write32(c6c, (test_value >> 10) & 0x3ffu);
  time.delay_us(kNv42SampleUs);
  uint32_t value = r.read32(tc) & 0x40000000u;
  r.write32(c6c, test_value & 0x3ffu);
  time.delay_us(kNv42SampleUs);
  const uint32_t second = r.read32(tc);
  value |= second & 0xa0000000u;
  // Step 8: restore in reverse order.
  r.write32(c6c, s_c6c);
  r.write32(c14, s_c14);
  r.write32(c1c, s_c1c);
  r.write32(dc, dacclk);
  r.write32(tc, s_test);
  r.write32(fp_tg, s_tg);
  r.write32(fp_hse, s_hse);
  r.write32(fp_hss, s_hss);
  r.write32(fp_htotal, s_htotal);
  const Nv30Status restored = restore_gpios(had, was);
  if (second == kAllOnes) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  if (gpio_status == Nv30Status::Ok) gpio_status = restored;
  if (gpio_status != Nv30Status::Ok) [[unlikely]] {
    return gpio_status;
  }
  *out = value;
  return Nv30Status::Ok;
}

Nv30Status Nv30DacLoad::detect_tv(uint32_t dac_offset, uint32_t vbios_tv_value, bool component_output, uint8_t quirk_pins, Nv30TvSense* out) {
  if (!offset_ok(dac_offset)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  Nv30TvSense sense;
  if (quirk_pins != 0) {
    sense.pins = static_cast<uint8_t>(quirk_pins & 0xeu);
    sense.connector = nv30_tv_connector_of_pins(sense.pins, component_output);
    sense.known = false;
    *out = sense;
    return Nv30Status::Ok;
  }
  const bool nv42 = chip_.is(0x42) || chip_.is(0x43);
  const uint32_t value = vbios_tv_value != 0 ? vbios_tv_value : nv42 ? kNv42TestValue : kTvTestValue;
  uint32_t s = 0;
  const Nv30Status status = nv42 ? sample_nv42(dac_offset, value, &s) : sample(dac_offset, true, value, &s);
  if (status != Nv30Status::Ok) [[unlikely]] {
    return status;
  }
  sense.pins = nv30_tv_pin_mask(s);
  sense.connector = nv30_tv_connector_of_pins(sense.pins, component_output);
  *out = sense;
  return Nv30Status::Ok;
}

// ---- Modes ----

Nv30Status nv30_tv_output_mode(Nv30TvStandard standard, NvEvoNv04Mode* out) {
  if (!standard_valid(standard) || !nv30_tv_is_ctv(standard)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const Nv30TvHdStandardRow& row = hd_row(standard);
  NvEvoNv04Mode m;
  m.clock_khz = row.clock_khz;
  m.hdisplay = row.h[0];
  m.hsync_start = row.h[1];
  m.hsync_end = row.h[2];
  m.htotal = row.h[3];
  m.vdisplay = row.v[0];
  m.vsync_start = row.v[1];
  m.vsync_end = row.v[2];
  m.vtotal = row.v[3];
  m.interlaced = row.interlaced;
  m.polarity_given = true;   // every component output mode has positive syncs (status file)
  *out = m;
  return Nv30Status::Ok;
}

Nv30Status nv30_tv_sd_mode(Nv30TvStandard standard, uint32_t index, NvEvoNv04Mode* out) {
  if (!standard_valid(standard) || nv30_tv_is_ctv(standard) || index >= kNv30TvSdModes) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const Nv30TvSdModeRow& row = kNv30TvSdModeList[index];
  const uint32_t rate = sd_row(standard).field_rate_mhz;
  NvEvoNv04Mode m;
  m.clock_khz = rate * row.h[3] / 1000u * row.v[3] / 1000u * (row.double_scan ? 2u : 1u);
  m.hdisplay = row.h[0];
  m.hsync_start = row.h[1];
  m.hsync_end = row.h[2];
  m.htotal = row.h[3];
  m.vdisplay = row.v[0];
  m.vsync_start = row.v[1];
  m.vsync_end = row.v[2];
  m.vtotal = row.v[3];
  m.double_scan = row.double_scan;
  m.polarity_given = true;
  m.hsync_negative = !row.hsync_positive;
  m.vsync_negative = !row.vsync_positive;
  *out = m;
  return Nv30Status::Ok;
}

Nv30Status nv30_tv_check_mode(Nv30TvStandard standard, const NvEvoNv04Mode& crtc) {
  if (!standard_valid(standard) || crtc.htotal == 0 || crtc.vtotal == 0 || crtc.hdisplay == 0 || crtc.vdisplay == 0) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  if (nv30_tv_is_ctv(standard)) {
    const Nv30TvHdStandardRow& out = hd_row(standard);
    const bool bad = (crtc.clock_khz > kNv30TvCtvMaxModeKhz) | (crtc.hdisplay > out.h[0]) | (crtc.vdisplay > out.v[0]) |
                     (crtc.interlaced != out.interlaced) | crtc.double_scan;
    if (bad) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
    return Nv30Status::Ok;
  }
  if (crtc.interlaced || crtc.clock_khz > kNv30TvSdMaxModeKhz) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint64_t pixels = uint64_t{crtc.htotal} * crtc.vtotal * (crtc.double_scan ? 2u : 1u);
  const uint64_t refresh_mhz = uint64_t{crtc.clock_khz} * 1'000'000u / pixels;
  const uint64_t rate = sd_row(standard).field_rate_mhz;
  const uint64_t distance = refresh_mhz > rate ? refresh_mhz - rate : rate - refresh_mhz;
  if (distance > kNv30TvRefreshToleranceMhz) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return Nv30Status::Ok;
}

// ---- Filters ----

void nv30_tv_filter_bank(uint32_t bank, uint32_t mode_size, uint32_t native_size, uint32_t overscan_value, uint8_t flicker, uint32_t out[4][7]) {
  const auto& params = kNv30TvFilterParams[bank & 1u];
  const uint64_t denominator = uint64_t{overscan_value} * native_size;
  int64_t rs = int64_t{1} << 16;
  if (denominator != 0) {
    const int64_t ratio = static_cast<int64_t>((uint64_t{mode_size} << 24) / denominator);
    rs = ratio > rs ? ratio : rs;
  }
  const int64_t fl = (int64_t{flicker > 100 ? 100 : flicker} - 50) * ((int64_t{1} << 24) / 100);
  for (uint32_t j = 0; j < 4; ++j) {
    const int64_t* p = params[j];
    for (int64_t i = 0; i < 7; ++i) {
      const int64_t i2 = i * i, i3 = i2 * i;
      const int64_t k1 = p[0] + p[1] * i + p[2] * i2 + p[3] * i3;
      const int64_t kr = p[4] + p[5] * i + p[6] * i2 + p[7] * i3;
      const int64_t kf = p[8] + p[9] * i + p[10] * i2 + p[11] * i3;
      const int64_t krf = p[12] + p[13] * i + p[14] * i2 + p[15] * i3;
      const int64_t c = k1 + kr * rs + kf * fl + krf * fl * rs;
      out[j][i] = static_cast<uint32_t>(static_cast<uint64_t>((c + (int64_t{1} << 47)) >> 39)) & 0x8000fe00u;
    }
  }
}

// ---- State ----

uint32_t nv30_tv_dacclk(const Nv30Chip& chip, uint32_t current, bool ctv, uint32_t head) {
  uint32_t v = (current & ~0x30u) | 1u;
  if (chip.curie) v |= kDacClkCurieTv;
  if (ctv) {
    v |= 0x20u;
    v = head != 0 ? v | 0x100u : v & ~0x100u;
  } else {
    v |= 0x10u;
  }
  return v;
}

Nv30Status nv30_tv_compute(const Nv30TvRequest& req, Nv30TvState* out) {
  const bool settings_bad = (req.head > 1) | (req.overscan > 100) | (req.flicker > 100) | (req.saturation > 100) | (req.hue > 100);
  const bool bad = settings_bad || !standard_valid(req.standard) || !offset_ok(req.dac_offset);
  if (bad) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  if (req.connector == Nv30TvConnector::Component && !component_standard(req.standard)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  Nv30Status s = nv30_tv_check_mode(req.standard, req.crtc);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  Nv30TvState st;
  st.standard = req.standard;
  st.ctv = nv30_tv_is_ctv(req.standard);
  st.head = req.head;
  st.dac_offset = req.dac_offset;

  if (st.ctv) {
    const Nv30TvHdStandardRow& row = hd_row(req.standard);
    for (uint32_t i = 0; i < kNv30CtvWords; ++i) st.ctv_words[i] = row.ctv[i];
    st.clock_khz = row.clock_khz;
    const int32_t hd = row.h[0], vd = row.v[0];
    st.fp_horiz[kFpDisplayEnd] = static_cast<uint32_t>(hd - 1);
    st.fp_horiz[kFpTotal] = row.h[3] - 1u;
    const int32_t extra = (hd - 600) / 40 - 1;
    st.fp_horiz[kFpCrtc] = static_cast<uint32_t>(hd + (extra > 1 ? extra : 1));
    st.fp_horiz[kFpSyncStart] = row.h[1] - 1u;
    st.fp_horiz[kFpSyncEnd] = row.h[2] - 1u;
    st.fp_vert[kFpDisplayEnd] = static_cast<uint32_t>(vd - 1);
    st.fp_vert[kFpTotal] = row.v[3] - 1u;
    st.fp_vert[kFpCrtc] = static_cast<uint32_t>(vd - 1);
    st.fp_vert[kFpSyncStart] = row.v[1] - 1u;
    st.fp_vert[kFpSyncEnd] = row.v[2] - 1u;
    st.fp_tg_control = kFpTgDispenPos | kFpTgReadProg | kFpTgWidth12 | kFpTgHsyncPos | kFpTgVsyncPos;
    st.fp_debug0 = kFpDebug0XScale | kFpDebug0YScale | kFpDebug0XBilinear | kFpDebug0YBilinear | kFpDebug0XRound | kFpDebug0YRound |
                   kFpDebug0Tmds;
    st.fp_debug2 = 0;
    st.fp_margin_color = kFpMarginBlackYCbCr;
    // Step 5, the rescaler: overscan forced to 100 for interlaced output.
    const int32_t overscan = row.interlaced ? 100 : req.overscan;
    int32_t hmargin = (hd - req.crtc.hdisplay) / 2, vmargin = (vd - req.crtc.vdisplay) / 2;
    const int32_t hcap = hmargin < hd / 20 ? hmargin : hd / 20, vcap = vmargin < vd / 20 ? vmargin : vd / 20;
    hmargin = nv30_interpolate(0, hcap, hmargin, overscan);
    vmargin = nv30_interpolate(0, vcap, vmargin, overscan);
    const uint32_t hratio = uint32_t{req.crtc.hdisplay} * 0x800u / static_cast<uint32_t>(hd - 2 * hmargin);
    const uint32_t vratio = (uint32_t{req.crtc.vdisplay} * 0x800u / static_cast<uint32_t>(vd - 2 * vmargin)) & ~3u;
    st.fp_horiz[kFpValidStart] = static_cast<uint32_t>(hmargin);
    st.fp_horiz[kFpValidEnd] = static_cast<uint32_t>(hd - hmargin - 1);
    st.fp_vert[kFpValidStart] = static_cast<uint32_t>(vmargin);
    st.fp_vert[kFpValidEnd] = static_cast<uint32_t>(vd - vmargin - 1);
    st.fp_debug1 = kFpDebug1YTest | (vratio & 0xfffu) << 16 | kFpDebug1XTest | (hratio & 0xfffu);
    *out = st;
    return Nv30Status::Ok;
  }

  const Nv30TvSdStandardRow& row = sd_row(req.standard);
  const bool lines576 = row.height == 576;
  st.clock_khz = kNv30TvSdClockKhz;
  st.fp_tg_control = kFpTgDisabled;
  Nv30PtvRegisters& p = st.ptv;
  p.d200 = 0x13111100u | (req.head != 0 ? 0x10u : 0u);
  switch (req.connector) {
    case Nv30TvConnector::SVideo: p.d204 = 0x11012; break;
    case Nv30TvConnector::Component: p.d204 = 0x111333; break;
    case Nv30TvConnector::Scart: p.d204 = 0x111012; break;
    case Nv30TvConnector::Composite:
    case Nv30TvConnector::Unknown:
      p.d204 = 0x2u | ((req.pins & 0x4u) != 0 ? 0x010000u : (req.pins & 0x2u) != 0 ? 0x100000u : 0x110000u);
      break;
  }
  const uint32_t overscan = nv30_tv_overscan_value(req.overscan);
  p.d208 = 0x40u | overscan << 8;
  p.d20c = 0x808010;
  p.d304 = 0x2d00000;
  p.d500 = 0xe8e0;
  p.d504 = 0x1710;
  p.d508 = lines576 ? 0x1200000u : 0xf00000u;
  p.d600[4] = 0x1e00000;
  p.d600[5] = lines576 ? 0x33u : 0x13u;
  nv30_tv_filter_bank(0, req.crtc.hdisplay, row.width, overscan, req.flicker, p.hfilter);
  nv30_tv_filter_bank(1, req.crtc.vdisplay, row.height, overscan, req.flicker, p.vfilter);
  for (uint32_t i = 0; i < 64; ++i) p.encoder[i] = row.image[i];
  p.encoder[0x07] = req.connector == Nv30TvConnector::Component                                          ? 0x14
                    : req.connector == Nv30TvConnector::SVideo || req.connector == Nv30TvConnector::Scart ? 0x18
                                                                                                          : 0x10;
  p.encoder[0x20] = static_cast<uint8_t>(nv30_interpolate(0, row.image[0x20], 255, req.saturation));
  p.encoder[0x22] = static_cast<uint8_t>(nv30_interpolate(0, row.image[0x22], 255, req.saturation));
  p.encoder[0x25] = static_cast<uint8_t>(uint32_t{req.hue} * 255u / 100u);
  *out = st;
  return Nv30Status::Ok;
}

void nv30_tv_head_state(const Nv30TvState& st, NvEvoNv04HeadState& head) {
  head.cr[kCr53] = 0x40;
  head.cr[kCr54] = 0;
  head.r630 = 2;
  head.tv_setup = 1;
  head.r8c0 = 0;
  for (uint32_t i = 0; i < 7; ++i) {
    head.fp_horiz[i] = st.fp_horiz[i];
    head.fp_vert[i] = st.fp_vert[i];
  }
  head.fp_tg_control = st.fp_tg_control;
  head.fp_debug[0] = st.fp_debug0;
  head.fp_debug[1] = st.fp_debug1;
  head.fp_debug[2] = st.fp_debug2;
  head.fp_margin_color = st.fp_margin_color;
  if (st.ctv) head.cr[kCr33] = static_cast<uint8_t>(head.cr[kCr33] | 1u | (st.head == 0 ? 8u : 0u));
  head.vpll_khz = st.clock_khz;
}

// ---- Encoder registers ----

void Nv30TvEncoder::write_bank(uint32_t base, const uint32_t bank[4][7]) {
  for (uint32_t j = 0; j < 4; ++j)
    for (uint32_t i = 0; i < 7; ++i) bar0_.write32(base + kFilterGroupOffset[j] + 4 * i, bank[j][i]);
}

void Nv30TvEncoder::read_bank(uint32_t base, uint32_t bank[4][7]) {
  for (uint32_t j = 0; j < 4; ++j)
    for (uint32_t i = 0; i < 7; ++i) bank[j][i] = bar0_.read32(base + kFilterGroupOffset[j] + 4 * i);
}

void Nv30TvEncoder::write_ptv(const Nv30PtvRegisters& p) {
  for (uint32_t i = 0; i < 64; ++i) {
    bar0_.write32(kPtvIndex, i);
    bar0_.write32(kPtvData, p.encoder[i]);
  }
  write_bank(kPtvHFilter, p.hfilter);
  write_bank(kPtvHFilter2, p.hfilter2);
  write_bank(kPtvVFilter, p.vfilter);
  const uint32_t regs[8][2] = {{kPtv200, p.d200}, {kPtv204, p.d204}, {kPtv208, p.d208}, {kPtv20c, p.d20c},
                               {kPtv304, p.d304}, {kPtv500, p.d500}, {kPtv504, p.d504}, {kPtv508, p.d508}};
  for (const auto& r : regs) bar0_.write32(r[0], r[1]);
  for (uint32_t i = 0; i < 6; ++i) bar0_.write32(kPtv600 + 4 * i, p.d600[i]);
  // Without the 0x3e pulse some settings do not take effect.
  bar0_.write32(kPtvIndex, 0x3e);
  bar0_.write32(kPtvData, 1);
  bar0_.write32(kPtvIndex, 0x3e);
  bar0_.write32(kPtvData, 0);
}

Nv30Status Nv30TvEncoder::save() {
  Nv30PtvRegisters p;
  p.d200 = bar0_.read32(kPtv200);
  if (p.d200 == kAllOnes) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  p.d204 = bar0_.read32(kPtv204);
  p.d208 = bar0_.read32(kPtv208);
  p.d20c = bar0_.read32(kPtv20c);
  p.d304 = bar0_.read32(kPtv304);
  p.d500 = bar0_.read32(kPtv500);
  p.d504 = bar0_.read32(kPtv504);
  p.d508 = bar0_.read32(kPtv508);
  for (uint32_t i = 0; i < 6; ++i) p.d600[i] = bar0_.read32(kPtv600 + 4 * i);
  read_bank(kPtvHFilter, p.hfilter);
  read_bank(kPtvHFilter2, p.hfilter2);
  read_bank(kPtvVFilter, p.vfilter);
  for (uint32_t i = 0; i < 64; ++i) {
    bar0_.write32(kPtvIndex, i);
    p.encoder[i] = static_cast<uint8_t>(bar0_.read32(kPtvData));
  }
  saved_ptv_ = p;
  saved_ = true;
  return Nv30Status::Ok;
}

Nv30Status Nv30TvEncoder::restore() {
  if (!saved_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  write_ptv(saved_ptv_);
  return Nv30Status::Ok;
}

Nv30Status Nv30TvEncoder::drive_tv_gpios(bool on) {
  if (gpio_ == nullptr) return Nv30Status::Ok;
  Nv30Status first = Nv30Status::Ok;
  constexpr uint8_t kOrder[2] = {kNv30GpioTvDac1, kNv30GpioTvDac0};   // TVDAC1 first, as section 12's DPMS names them
  for (uint8_t function : kOrder) {
    const Nv30Status s = gpio_->set(function, on);
    if (s != Nv30Status::Ok && s != Nv30Status::Unsupported && first == Nv30Status::Ok) [[unlikely]] {
      first = s;   // a board without the line has nothing to drive
    }
  }
  return first;
}

Nv30Status Nv30TvEncoder::prepare(const Nv30TvState& st) {
  if (st.head > 1 || !offset_ok(st.dac_offset)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  if (bar0_.read32(kPtv200) == kAllOnes) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  bar0_.update32(kPtv200, 1u, 0u);
  bar0_.write32(kFpTgControl + st.head * kHeadStride, kFpTgDisabled);
  on_ = false;
  return drive_tv_gpios(false);
}

Nv30Status Nv30TvEncoder::route_dac(const Nv30TvState& st) {
  if (st.head > 1 || !offset_ok(st.dac_offset)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint32_t dc = kDacClk + st.dac_offset;
  const uint32_t current = bar0_.read32(dc);
  if (current == kAllOnes) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  bar0_.write32(dc, nv30_tv_dacclk(chip_, current, st.ctv, st.head));
  return Nv30Status::Ok;
}

Nv30Status Nv30TvEncoder::load(const Nv30TvState& st) {
  if (st.head > 1 || !offset_ok(st.dac_offset)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  if (st.ctv) {
    const uint32_t base = kCtv + st.head * kHeadStride;
    for (uint32_t i = 0; i < kNv30CtvWords; ++i) bar0_.write32(base + 4 * i, st.ctv_words[i]);
  } else {
    write_ptv(st.ptv);
  }
  current_ = st;
  loaded_ = true;
  return Nv30Status::Ok;
}

Nv30Status Nv30TvEncoder::set_dpms(bool on, bool dac_shared_on) {
  if (!loaded_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  const Nv30TvState& st = current_;
  uint32_t d200 = (st.ctv ? bar0_.read32(kPtv200) : st.ptv.d200) & ~1u;
  const uint32_t fp_tg = kFpTgControl + st.head * kHeadStride;
  if (st.ctv) {
    bar0_.write32(fp_tg, on ? st.fp_tg_control : kFpTgDisabled);
  } else {
    bar0_.write32(fp_tg, kFpTgDisabled);
    d200 |= on ? 1u : 0u;
  }
  bar0_.write32(kPtv200, d200);
  const Nv30Status gpio = drive_tv_gpios(on);
  const uint32_t dc = kDacClk + st.dac_offset;
  if (on) {
    bar0_.update32(dc, 1u, 1u);
  } else if (!dac_shared_on) {
    bar0_.update32(dc, 1u, 0u);
  }
  on_ = on;
  return gpio;
}

Nv30Status Nv30TvEncoder::commit() {
  if (!loaded_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  bar0_.write32(kTestControl + current_.dac_offset, chip_.chipset < 0x44 ? 0xf0000000u : 0x00100000u);
  return set_dpms(true, true);
}

Nv30Status Nv30TvEncoder::resume() {
  if (!loaded_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  const bool was_on = on_;
  const Nv30TvState st = current_;
  Nv30Status s = route_dac(st);
  if (s != Nv30Status::Ok) [[unlikely]] {
    return s;
  }
  s = load(st);
  if (s != Nv30Status::Ok || !was_on) {
    return s;
  }
  return commit();
}

// ---- External encoder ----

Nv30Status Nv30ExternalTvHead::bind(uint32_t head, bool head_drives_panel) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  driver::IRegisterSpace& r = vga_.bar0();
  if (head_drives_panel) {
    r.write32(kFpTgControl + head * kHeadStride, kFpTgDisabled);
    vga_.time().delay_us(kPanelOffUs);
    vga_.update_crtc(head, kCr33, kCr33RoutingBits, 0);
  }
  for (uint32_t h = 0; h < vga_.config().heads && h < 2; ++h) {
    vga_.update_crtc(h, kCr49, kCr49TvBind, h == head ? kCr49TvBind : 0);
  }
  r.write32(kTvSetup + head * kHeadStride, 0);
  return Nv30Status::Ok;
}

void Nv30ExternalTvHead::head_state(uint16_t htotal, uint16_t vtotal, NvEvoNv04HeadState& s) {
  // NvEvoNv04HeadState::tv holds 0x680720 - 0x680738 in address order.
  s.tv[0] = vtotal;   // TV_VTOTAL
  s.tv[1] = 1;        // TV_VSKEW
  s.tv[2] = 1;        // TV_VSYNC_DELAY
  s.tv[3] = htotal;   // TV_HTOTAL
  s.tv[4] = 1;        // TV_HSKEW
  s.tv[5] = 1;        // TV_HSYNC_DELAY
  s.tv[6] = 64;       // TV_HSYNC_DELAY2
  s.tv_setup = 0;
  s.cr[kCr49] = static_cast<uint8_t>(s.cr[kCr49] | kCr49TvBind);
}

Nv30Status Nv30ExternalTvHead::set_clock_select(uint32_t head, bool on) {
  if (vga_.check_head(head) != NvEvoStatus::Ok) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  driver::IRegisterSpace& r = vga_.bar0();
  const uint32_t select = r.read32(kPllCoeffSelect);
  if (select == kAllOnes) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  uint32_t value = select & ~(0xfu << 16);
  if (on) value |= 3u << (16 + 2 * head);
  r.write32(kPllCoeffSelect, value);
  if (on) vga_.update_crtc(head, kCr1a, kCr1aHsyncInhibit, kCr1aHsyncInhibit);
  return Nv30Status::Ok;
}

}  // namespace hardware::nv_nv30
