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

// The firmware-driven display of Vc4Display (W4; docs/Hardware/Broadcom/Vc4Display.FirmwareKms.md) against a pretend firmware written from the
// document (tests/FakeVc4DisplayFirmwareKms.hpp) and an SMI register model: the byte layout of set_plane and set_timings, the timing decoder on every
// size and every single-bit flip of a firmware answer, the start-up sequence (old firmware, no displays, refused calls, untrusted ids), the SMI and
// BCM2712 vblank interrupt, the mode check (HDMI clock limits, 85 Hz), mode setting and disable order, the DRM format and modifier table, plane
// refusals, the EDID block and the operations the interface does not offer.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeVc4DisplayFirmwareKms.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmwareKms.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using FS = FkmsStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const DisplayMode k1080p{148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false};
const DisplayMode k4k60{594000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250, false, false};

std::vector<uint32_t> timing_words(const FkmsTimings& t) {
  std::vector<uint32_t> words(kSetTimingsWords);
  CHECK(encode_timings(t, ArrayView<uint32_t>(words.data(), words.size())));
  return words;
}

void layouts() {
  FkmsPlane p;
  p.display = 7;
  p.plane_id = 3;
  p.image_type = 44;
  p.layer = -127;
  p.width = 1920;
  p.height = 1080;
  p.pitch = 7680;
  p.vpitch = 0;
  p.src_x = 0x10000;
  p.src_y = 0x20000;
  p.src_w = 1918u << 16;
  p.src_h = 1078u << 16;
  p.dst_x = -5;
  p.dst_y = 6;
  p.dst_w = 1280;
  p.dst_h = 720;
  p.alpha = 0x80;
  p.num_planes = 1;
  p.is_vu = 0;
  p.color_encoding = 1;
  p.planes[0] = 0xc0100000;
  p.transform = kFkmsRotate180;
  uint32_t words[kSetPlaneWords] = {};
  CHECK(encode_set_plane(p, words));
  CHECK(words[0] == 0x812c0307);            // display 7, plane 3, type 44, layer -127 (0x81)
  CHECK(words[1] == ((1080u << 16) | 1920));
  CHECK(words[2] == 7680);                  // pitch, vpitch 0
  CHECK(words[3] == 0x10000 && words[4] == 0x20000 && words[5] == (1918u << 16) && words[6] == (1078u << 16));
  CHECK(words[7] == ((6u << 16) | 0xfffb));
  CHECK(words[8] == ((720u << 16) | 1280));
  CHECK(words[9] == 0x01000180);            // alpha 0x80, 1 plane, is_vu 0, encoding 1
  CHECK(words[10] == 0xc0100000 && words[11] == 0 && words[12] == 0 && words[13] == 0);
  CHECK(words[14] == 2);
  FkmsPlane back;
  CHECK(decode_set_plane(words, &back));
  CHECK(back.layer == -127 && back.dst_x == -5 && back.planes[0] == 0xc0100000 && back.transform == 2 && back.alpha == 0x80);
  uint32_t short_words[kSetPlaneWords - 1] = {};
  CHECK(!encode_set_plane(p, short_words) && !decode_set_plane(short_words, &back));

  FkmsModeOptions options;
  options.video_id_code = 16;
  options.aspect = FkmsAspect::Ratio16x9;
  options.limited_range = true;
  const Optional<FkmsTimings> t = timings_of_mode(2, k1080p, options);
  CHECK(t.has_value());
  const std::vector<uint32_t> w = timing_words(*t);
  CHECK(w[0] == ((16u << 16) | 2));         // display 2, padding, VIC 16
  CHECK(w[1] == 148500);
  CHECK(w[2] == ((2008u << 16) | 1920) && w[3] == ((2200u << 16) | 2052));
  CHECK(w[4] == ((1080u << 16) | 0));        // hskew 0, vdisplay
  CHECK(w[5] == ((1089u << 16) | 1084) && w[6] == ((0u << 16) | 1125));
  CHECK(w[7] == 60);                         // vrefresh 60, padding
  CHECK(w[8] == (kFkmsHsyncPositive | kFkmsVsyncPositive | (2u << 4) | kFkmsLimitedRange));
  DisplayMode odd = k1080p;
  odd.hsync_negative = true;
  odd.interlaced = true;
  odd.double_clock = true;
  FkmsModeOptions dvi;
  dvi.dvi = true;
  CHECK(timing_words(*timings_of_mode(0, odd, dvi))[8] == (kFkmsVsyncPositive | kFkmsInterlaced | kFkmsDvi | kFkmsDoubleClock));
  CHECK(timing_words(*timings_of_mode(0, odd, dvi))[7] == 120);   // fields
  DisplayMode huge = k1080p;
  huge.htotal = 70000;
  CHECK(!timings_of_mode(0, huge, options));
  FkmsModeOptions bad_aspect;
  bad_aspect.aspect = static_cast<FkmsAspect>(5);
  CHECK(!timings_of_mode(0, k1080p, bad_aspect));
  CHECK(mode_refresh_hz(k4k60) == 60);
  DisplayMode zero;
  CHECK(mode_refresh_hz(zero) == 0);

  // Round trip through the decoder, and the decoder on every size and every bit flip.
  FkmsTimings decoded;
  CHECK(decode_timings(ArrayView<const uint32_t>(w.data(), w.size()), &decoded));
  const Optional<DisplayMode> mode = mode_of_timings(decoded);
  CHECK(mode && mode->hdisplay == 1920 && mode->vtotal == 1125 && !mode->hsync_negative && mode->clock_khz == 148500);
  for (uint32_t size = 0; size <= kSetTimingsWords + 1; ++size) {
    std::vector<uint32_t> part(size, 0);
    for (uint32_t i = 0; i < size && i < w.size(); ++i) part[i] = w[i];
    CHECK(decode_timings(ArrayView<const uint32_t>(part.data(), part.size()), &decoded) == (size == kSetTimingsWords));
  }
  for (uint32_t bit = 0; bit < kSetTimingsWords * 32; ++bit) {
    std::vector<uint32_t> flipped = w;
    flipped[bit / 32] ^= uint32_t{1} << (bit % 32);
    CHECK(decode_timings(ArrayView<const uint32_t>(flipped.data(), flipped.size()), &decoded));
    const Optional<DisplayMode> m = mode_of_timings(decoded);
    if (m) CHECK(mode_is_ordered(*m));
    if (decoded.clock_khz == 0) CHECK(!m);
  }
  // Out of order: refused.
  FkmsTimings bad = decoded;
  bad = *t;
  bad.hsync_start = 1900;
  CHECK(!mode_of_timings(bad));
}

struct Rig {
  FakeVc4FirmwareKms fw;
  VcMailbox mailbox{fw, fw};
  RegisterModel smi{"smi", 0x20};
  FirmwareKms kms;
  explicit Rig(bool with_smi = true) : kms(mailbox, with_smi ? &smi : nullptr) {}
};

void start_up() {
  {
    Rig rig;
    rig.smi.poke(kSmiCs, 0xffff);
    CHECK(rig.kms.set_plane(2, 0, nullptr, 0) == FS::NotStarted);
    CHECK(rig.kms.start() == FS::Ok && rig.kms.started());
    CHECK(rig.kms.display_count() == 2);
    CHECK(*rig.kms.display_id(0) == 2 && *rig.kms.display_id(1) == 7 && !rig.kms.display_id(2));
    CHECK(*rig.kms.index_of(7) == 1 && !rig.kms.index_of(3));
    CHECK(rig.kms.max_pixel_clock_hz(2) == 600000000 && rig.kms.max_pixel_clock_hz(7) == 340000000 && rig.kms.max_pixel_clock_hz(0) == 0);
    CHECK(rig.fw.tags == std::vector<std::string>({"blank 0 1", "blank 1 1"}));
    CHECK(rig.smi.writes_to(kSmiCs) == std::vector<uint64_t>({0}));
  }
  {
    // An old firmware: GET_NUM_DISPLAYS refused, one display; GET_DISPLAY_ID refused, the index is the id.
    Rig rig(false);
    rig.fw.num_displays_fails = true;
    rig.fw.id_fails = true;
    CHECK(rig.kms.start() == FS::Ok);
    CHECK(rig.kms.display_count() == 1 && *rig.kms.display_id(0) == 0);
  }
  {
    Rig rig;
    rig.fw.num_displays = 0;
    CHECK(rig.kms.start() == FS::NoDisplays && !rig.kms.started());
  }
  {
    Rig rig;
    rig.fw.cfg_fails = true;
    CHECK(rig.kms.start() == FS::MailboxFailed && !rig.kms.started() && rig.kms.display_count() == 0);
    CHECK(rig.fw.tags.empty() && rig.smi.write_count() == 0);
  }
  {
    // Untrusted answers: an id past the table, two indices with one id, more displays than CRTCs.
    Rig rig;
    rig.fw.ids[1] = 9;
    CHECK(rig.kms.start() == FS::MailboxFailed);
    rig.fw.ids[1] = 2;
    CHECK(rig.kms.start() == FS::MailboxFailed);
    rig.fw.ids[1] = 7;
    rig.fw.num_displays = 40;                      // only eight CRTCs are made
    CHECK(rig.kms.start() == FS::Ok && rig.kms.display_count() == 8);
    CHECK(*rig.kms.display_id(7) == 6);
  }
}

void interrupts() {
  Rig rig;
  CHECK(rig.kms.start() == FS::Ok);
  uint32_t displays = 0xff;
  // No SMICS interrupt bit: not the firmware's.
  CHECK(!rig.kms.handle_interrupt(&displays) && displays == 0);
  // An old firmware: SMIDSW0's upper half is not 0xabcd: every display.
  rig.smi.poke(kSmiCs, 1u << 10);
  rig.smi.poke(kSmiDsw0, 0x00000001);
  const uint64_t from = rig.smi.write_count();
  CHECK(rig.kms.handle_interrupt(&displays) && displays == 3);
  CHECK(rig.smi.wrote_exactly({{kSmiCs, 0}}, from));
  CHECK(rig.kms.vblank_count(0) == 1 && rig.kms.vblank_count(1) == 1);
  // New firmware: display 0 only.
  rig.smi.poke(kSmiCs, 1u << 9);
  rig.smi.poke(kSmiDsw0, kSmiDswMagic | 1);
  rig.smi.poke(kSmiDsw1, kSmiDswMagic);
  uint64_t mark = rig.smi.write_count();
  CHECK(rig.kms.handle_interrupt(&displays) && displays == 1);
  CHECK(rig.smi.wrote_exactly({{kSmiCs, 0}, {kSmiDsw0, kSmiDswMagic}}, mark));
  // Display 1 only.
  rig.smi.poke(kSmiCs, 1u << 11);
  rig.smi.poke(kSmiDsw0, kSmiDswMagic);
  rig.smi.poke(kSmiDsw1, kSmiDswMagic | 1);
  mark = rig.smi.write_count();
  CHECK(rig.kms.handle_interrupt(&displays) && displays == 2);
  CHECK(rig.smi.wrote_exactly({{kSmiCs, 0}, {kSmiDsw1, kSmiDswMagic}}, mark));
  // An interrupt bit and no display flagged: the firmware's, no vblank.
  rig.smi.poke(kSmiCs, 1u << 9);
  rig.smi.poke(kSmiDsw1, kSmiDswMagic);
  CHECK(rig.kms.handle_interrupt(&displays) && displays == 0);
  CHECK(rig.kms.vblank_count(0) == 2 && rig.kms.vblank_count(1) == 2);
  // One display: SMIDSW1 is not read.
  Rig one;
  one.fw.num_displays = 1;
  CHECK(one.kms.start() == FS::Ok);
  one.smi.poke(kSmiCs, 1u << 9);
  one.smi.poke(kSmiDsw0, kSmiDswMagic | 1);
  CHECK(one.kms.handle_interrupt(&displays) && displays == 1);
  CHECK(one.smi.read_count(kSmiDsw1) == 0);
  // BCM2712: no registers, every interrupt is every display's.
  Rig plain(false);
  CHECK(plain.kms.start() == FS::Ok);
  CHECK(plain.kms.handle_interrupt(&displays) && displays == 3);
  CHECK(plain.kms.vblank_count(1) == 1);
  CHECK(rig.smi.violations().empty());
}

void modes() {
  Rig rig;
  CHECK(rig.kms.start() == FS::Ok);
  // The HDMI0 limit is 600 MHz, HDMI1 340 MHz.
  CHECK(rig.kms.check_mode(2, k4k60) == FS::Ok);
  CHECK(rig.kms.check_mode(7, k4k60) == FS::ClockTooHigh);
  CHECK(rig.kms.check_mode(7, k1080p) == FS::Ok);
  CHECK(rig.kms.check_mode(3, k1080p) == FS::BadDisplay);
  DisplayMode fast = k1080p;
  fast.clock_khz = 148500 * 86 / 60 + 100;   // 86 Hz
  CHECK(rig.kms.check_mode(2, fast) == FS::RefreshTooHigh);
  fast.clock_khz = 148500 * 85 / 60;           // 85 Hz
  CHECK(rig.kms.check_mode(2, fast) == FS::Ok);
  DisplayMode unordered = k1080p;
  unordered.hsync_end = 2000;
  CHECK(rig.kms.check_mode(2, unordered) == FS::BadMode);
  // No limit: entry 0 of 0.
  Rig free_rig;
  free_rig.fw.cfg[0] = 0;
  CHECK(free_rig.kms.start() == FS::Ok);
  DisplayMode wide = k4k60;
  wide.clock_khz = 900000;
  wide.vtotal = 4000;                          // keeps the refresh below 85 Hz
  CHECK(free_rig.kms.check_mode(2, wide) == FS::Ok);

  // Enable: SET_TIMING, then power on.
  rig.fw.tags.clear();
  FkmsModeOptions options;
  options.video_id_code = 16;
  CHECK(rig.kms.enable(2, k1080p, options) == FS::Ok);
  CHECK(rig.fw.tags == std::vector<std::string>({"timing 2", "power 2 1"}));
  CHECK(rig.fw.timings.back()[4] == (148500 & 0xff) && rig.fw.timings.back()[2] == 16);
  CHECK(rig.fw.power[2] == 1);
  CHECK(rig.kms.enable(7, k4k60, options) == FS::ClockTooHigh);
  rig.fw.timing_fails = true;
  rig.fw.tags.clear();
  CHECK(rig.kms.enable(7, k1080p, options) == FS::MailboxFailed);
  CHECK(rig.fw.tags == std::vector<std::string>({"timing 7"}));   // no power after a refused timing
  rig.fw.timing_fails = false;
  rig.fw.power_fails = true;
  CHECK(rig.kms.enable(7, k1080p, options) == FS::MailboxFailed);
  rig.fw.power_fails = false;
  // Disable: power off, then all eight planes blanked.
  rig.fw.tags.clear();
  rig.fw.planes.clear();
  CHECK(rig.kms.disable(2) == FS::Ok);
  CHECK(rig.fw.tags.size() == 9 && rig.fw.tags[0] == "power 2 0" && rig.fw.tags[8] == "plane 2 7");
  CHECK(rig.fw.power[2] == 0);
  for (uint32_t i = 0; i < 8; ++i) {
    const FkmsDecodedPlane& p = rig.fw.planes[i];
    CHECK(p.display == 2 && p.plane_id == i && p.image_type == 0 && p.width == 0 && p.planes[0] == 0 && p.num_planes == 0);
  }
  // A failing power-off still blanks the planes, and reports the failure.
  rig.fw.power_fails = true;
  rig.fw.planes.clear();
  CHECK(rig.kms.disable(2) == FS::MailboxFailed);
  CHECK(rig.fw.planes.size() == 8);
  rig.fw.power_fails = false;
  CHECK(rig.kms.disable(4) == FS::BadDisplay);
  CHECK(rig.kms.async_flip() == FS::Unsupported);
}

void fixed_modes_and_edid() {
  Rig rig;
  rig.fw.ids[0] = 0;   // a DSI panel on index 0 with a fixed mode
  const FkmsTimings panel = *timings_of_mode(0, DisplayMode{30000, 800, 840, 888, 928, 480, 493, 496, 525, false, false, true, true},
                                             FkmsModeOptions());
  const std::vector<uint32_t> words = timing_words(panel);
  for (uint32_t i = 0; i < 9; ++i) rig.fw.fixed_timing[0][i] = words[i];
  CHECK(rig.kms.start() == FS::Ok);
  Optional<DisplayMode> mode;
  CHECK(rig.kms.fixed_mode(0, &mode) == FS::Ok);
  CHECK(mode && mode->hdisplay == 800 && mode->vtotal == 525 && mode->clock_khz == 30000 && mode->hsync_negative && mode->vsync_negative);
  // HDMI1: clock 0, no fixed mode.
  CHECK(rig.kms.fixed_mode(7, &mode) == FS::Ok && !mode);
  CHECK(rig.kms.fixed_mode(5, &mode) == FS::BadDisplay);
  // Every single-bit flip of the firmware's answer: never a crash; an answer either gives an ordered mode, no mode, or BadMode.
  for (uint32_t bit = 0; bit < 9 * 32; ++bit) {
    for (uint32_t i = 0; i < 9; ++i) rig.fw.fixed_timing[0][i] = words[i];
    rig.fw.fixed_timing[0][bit / 32] ^= uint32_t{1} << (bit % 32);
    const FkmsStatus status = rig.kms.fixed_mode(0, &mode);
    CHECK(status == FS::Ok || status == FS::BadMode);
    if (mode) CHECK(mode_is_ordered(*mode));
    if (status == FS::BadMode) CHECK(!mode);
  }
  // EDID blocks.
  for (uint32_t i = 0; i < 128; ++i) {
    rig.fw.edid[7][0][i] = static_cast<uint8_t>(i);
    rig.fw.edid[7][1][i] = static_cast<uint8_t>(255 - i);
  }
  uint8_t block[128] = {};
  CHECK(rig.kms.read_edid_block(7, 1, ByteView(block, 128)) == FS::Ok);
  CHECK(block[0] == 255 && block[127] == 128);
  CHECK(rig.kms.read_edid_block(7, 0, ByteView(block, 128)) == FS::Ok && block[5] == 5);
  CHECK(rig.kms.read_edid_block(7, 2, ByteView(block, 128)) == FS::MailboxFailed);   // the firmware has no third block
  CHECK(rig.kms.read_edid_block(7, 0, ByteView(block, 127)) == FS::BadMode);
  CHECK(rig.kms.read_edid_block(3, 0, ByteView(block, 128)) == FS::BadDisplay);
  rig.fw.edid_used_bytes = 64;   // a short answer
  CHECK(rig.kms.read_edid_block(7, 0, ByteView(block, 128)) == FS::MailboxFailed);
}

PlaneState linear(table::Format format, uint32_t width, uint32_t height, uint32_t pitch, uint64_t address) {
  PlaneState s;
  s.format = format;
  s.fb_width = width;
  s.fb_height = height;
  s.pitch[0] = pitch;
  s.address[0] = address;
  s.src_w = width << 16;
  s.src_h = height << 16;
  s.crtc_w = width;
  s.crtc_h = height;
  return s;
}

uint8_t type_of(const PlaneState& s) {
  FkmsStatus status = FS::Ok;
  const Optional<FkmsPlane> p = fkms_plane_of(2, 0, s, 0, &status);
  return p ? p->image_type : 0;
}

void planes() {
  using F = table::Format;
  // The format table of section 4.
  const struct { F format; Layout layout; uint8_t type; } kTable[] = {
      {F::Rgb565, Layout::Linear, 1},    {F::Yuv420, Layout::Linear, 3},     {F::Yvu420, Layout::Linear, 3},  {F::Bgr888, Layout::Linear, 5},
      {F::Abgr8888, Layout::Linear, 15}, {F::Nv12, Layout::Sand128, 19},     {F::Argb8888, Layout::TFormat, 20},
      {F::Xrgb8888, Layout::TFormat, 21}, {F::Rgb565, Layout::TFormat, 25},  {F::Rgb888, Layout::Linear, 31},
      {F::Yuv422, Layout::Linear, 42},   {F::Argb8888, Layout::Linear, 43},  {F::Xrgb8888, Layout::Linear, 44},
      {F::Xbgr8888, Layout::Linear, 49}, {F::Nv12, Layout::Linear, 52},      {F::Nv21, Layout::Linear, 52},   {F::P030, Layout::Sand128, 59},
      // Not offered by the firmware.
      {F::Argb1555, Layout::Linear, 0},  {F::Nv16, Layout::Linear, 0},       {F::Xrgb8888, Layout::Sand128, 0},
      {F::Abgr8888, Layout::TFormat, 0}, {F::Xrgb8888, Layout::Uif, 0},      {F::Xrgb2101010, Layout::Linear, 0},
  };
  for (const auto& row : kTable) {
    PlaneState s = linear(row.format, 64, 64, 256, 0x1000);
    s.layout = row.layout;
    s.sand_height = 96;
    s.address[1] = 0x9000;
    s.address[2] = 0x20000;
    s.pitch[1] = s.pitch[2] = 128;
    CHECK(type_of(s) == row.type);
  }
  // A full plane.
  PlaneState s = linear(F::Nv21, 1920, 1080, 1920, 0xc0100000);
  s.address[1] = 0xc0300000;
  s.pitch[1] = 1920;
  s.src_x = 0x8000;
  s.crtc_x = -10;
  s.crtc_y = 20;
  s.crtc_w = 1280;
  s.crtc_h = 720;
  s.alpha = 0x7fff;
  s.reflect_y = true;
  s.encoding = ColorEncoding::Bt709;
  FkmsStatus status = FS::Ok;
  Optional<FkmsPlane> p = fkms_plane_of(7, 5, s, 3, &status);
  CHECK(p && status == FS::Ok);
  CHECK(p->display == 7 && p->plane_id == 5 && p->image_type == 52 && p->layer == 3 && p->width == 1920 && p->pitch == 1920);
  CHECK(p->src_x == 0x8000 && p->dst_x == -10 && p->dst_y == 20 && p->dst_w == 1280 && p->alpha == 0x7f);
  CHECK(p->num_planes == 2 && p->is_vu == 1 && p->color_encoding == fkms_encoding::kBt709Limited);
  CHECK(p->planes[0] == 0xc0100000 && p->planes[1] == 0xc0300000 && p->planes[2] == 0 && p->planes[3] == 0);
  CHECK(p->transform == kFkmsFlipVertical);
  // zpos 0 is the bottom layer.
  CHECK(fkms_plane_of(7, 0, s, 0, &status)->layer == -127);
  // Transforms.
  s.reflect_x = true;
  CHECK(fkms_plane_of(7, 0, s, 0, &status)->transform == kFkmsRotate180);
  s.reflect_y = false;
  CHECK(fkms_plane_of(7, 0, s, 0, &status)->transform == kFkmsFlipHorizontal);
  // Encodings: full-range BT.601 is JPEG; full-range BT.709 and BT.2020 do not exist.
  s.encoding = ColorEncoding::Bt601;
  s.range = ColorRange::Full;
  CHECK(fkms_plane_of(7, 0, s, 0, &status)->color_encoding == fkms_encoding::kJpeg);
  s.encoding = ColorEncoding::Bt2020;
  s.range = ColorRange::Limited;
  CHECK(fkms_plane_of(7, 0, s, 0, &status)->color_encoding == fkms_encoding::kBt2020Limited);
  s.range = ColorRange::Full;
  CHECK(!fkms_plane_of(7, 0, s, 0, &status) && status == FS::BadPlane);
  s.encoding = ColorEncoding::Bt709;
  CHECK(!fkms_plane_of(7, 0, s, 0, &status));
  // RGB planes ignore the encoding.
  PlaneState rgb = linear(F::Xrgb8888, 64, 64, 256, 0x1000);
  rgb.encoding = ColorEncoding::Bt2020;
  rgb.range = ColorRange::Full;
  CHECK(fkms_plane_of(2, 0, rgb, 1, &status) && status == FS::Ok);
  // YUV420_S: V exactly one chroma pitch after U.
  PlaneState yuv = linear(F::Yuv420, 64, 64, 64, 0x10000);
  yuv.address[1] = 0x20000;
  yuv.pitch[1] = yuv.pitch[2] = 32;
  yuv.address[2] = 0x20020;
  CHECK(type_of(yuv) == fkms_image::kYuv420S);
  yuv.address[2] = 0x30000;
  CHECK(type_of(yuv) == fkms_image::kYuv420);
  // SAND128: pitch carries the column height.
  PlaneState sand = linear(F::Nv12, 64, 64, 0, 0x10000);
  sand.layout = Layout::Sand128;
  sand.sand_height = 1088;
  sand.address[1] = 0x20000;
  CHECK(fkms_plane_of(2, 0, sand, 1, &status)->pitch == 1088);
  // Refusals: sizes past 16 bits, an address past 32 bits, plane 8, zpos above 127.
  PlaneState big = linear(F::Xrgb8888, 70000, 4, 280000, 0x1000);
  CHECK(!fkms_plane_of(2, 0, big, 0, &status) && status == FS::BadPlane);
  PlaneState far = linear(F::Xrgb8888, 64, 64, 256, uint64_t{1} << 32);
  CHECK(!fkms_plane_of(2, 0, far, 0, &status));
  PlaneState off = linear(F::Xrgb8888, 64, 64, 256, 0x1000);
  off.crtc_x = 40000;
  CHECK(!fkms_plane_of(2, 0, off, 0, &status));
  CHECK(!fkms_plane_of(2, 8, rgb, 0, &status));
  CHECK(!fkms_plane_of(2, 0, rgb, 128, &status));

  // Through the firmware.
  Rig rig;
  CHECK(rig.kms.start() == FS::Ok);
  rig.fw.tags.clear();
  const PlaneState primary = linear(F::Xrgb8888, 1920, 1080, 7680, 0xc0100000);
  CHECK(rig.kms.set_plane(2, 0, &primary, 0) == FS::Ok);
  CHECK(rig.fw.tags == std::vector<std::string>({"plane 2 0"}));
  const FkmsDecodedPlane& sent = rig.fw.planes.back();
  CHECK(sent.image_type == 44 && sent.layer == -127 && sent.width == 1920 && sent.height == 1080 && sent.pitch == 7680 && sent.src_w == (1920u << 16));
  CHECK(sent.dst_w == 1920 && sent.alpha == 0xff && sent.num_planes == 1 && sent.planes[0] == 0xc0100000 && sent.transform == 0);
  CHECK(rig.kms.set_plane(2, 8, &primary, 0) == FS::BadPlane);
  CHECK(rig.kms.set_plane(3, 0, &primary, 0) == FS::BadDisplay);
  CHECK(rig.kms.set_plane(2, 1, &far, 1) == FS::BadPlane);
  CHECK(rig.fw.tags.size() == 1);   // refusals send nothing
  rig.fw.plane_fails = true;
  CHECK(rig.kms.set_plane(2, 0, &primary, 0) == FS::MailboxFailed);
}

}  // namespace

int main() {
  layouts();
  start_up();
  interrupts();
  modes();
  fixed_modes_and_edid();
  planes();
  if (g_failed) {
    printf("Vc4DisplayFirmwareKmsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayFirmwareKmsTest: all passed\n");
  return 0;
}
