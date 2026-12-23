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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmwareKms.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vc4_display {

namespace {

constexpr bool fits16(uint32_t value) { return value <= 0xffff; }
constexpr bool fits_s16(int32_t value) { return value >= -32768 && value <= 32767; }

// The colour encoding code of a YUV plane; empty for what the interface does not offer (full-range BT.709 and BT.2020).
Optional<uint8_t> encoding_code(ColorEncoding encoding, ColorRange range) {
  const bool full = range == ColorRange::Full;
  switch (encoding) {
    case ColorEncoding::Bt601: return full ? fkms_encoding::kJpeg : fkms_encoding::kBt601Limited;
    case ColorEncoding::Bt709: if (full) return {}; return fkms_encoding::kBt709Limited;
    case ColorEncoding::Bt2020: if (full) return {}; return fkms_encoding::kBt2020Limited;
  }
  return {};
}

// vc_image_type of a format in a layout (section 4); 0 when the firmware has none for it.
uint8_t image_type(const PlaneState& state) {
  using F = table::Format;
  switch (state.layout) {
    case Layout::Linear:
      switch (state.format) {
        case F::Rgb565: return fkms_image::kRgb565;
        case F::Yuv420:
          // Line-interleaved chroma: V starts exactly one chroma pitch after U.
          if (state.pitch[1] != 0 && state.address[2] == state.address[1] + state.pitch[1]) return fkms_image::kYuv420S;
          return fkms_image::kYuv420;
        case F::Yvu420: return fkms_image::kYuv420;
        case F::Bgr888: return fkms_image::kRgb888;
        case F::Abgr8888: return fkms_image::kRgba32;
        case F::Rgb888: return fkms_image::kBgr888;
        case F::Yuv422: return fkms_image::kYuv422Planar;
        case F::Argb8888: return fkms_image::kArgb8888;
        case F::Xrgb8888: return fkms_image::kXrgb8888;
        case F::Xbgr8888: return fkms_image::kRgbx32;
        case F::Nv12:
        case F::Nv21: return fkms_image::kYuv420Sp;
        default: return 0;
      }
    case Layout::TFormat:
      switch (state.format) {
        case F::Argb8888: return fkms_image::kTfRgba32;
        case F::Xrgb8888: return fkms_image::kTfRgbx32;
        case F::Rgb565: return fkms_image::kTfRgb565;
        default: return 0;
      }
    case Layout::Sand128:
      if (state.format == F::Nv12) return fkms_image::kYuvUv;
      if (state.format == F::P030) return fkms_image::kYuv10Col;
      return 0;
    default: return 0;
  }
}

bool call_words(VcMailbox& mailbox, uint32_t tag, ArrayView<const uint32_t> request, ArrayView<uint32_t> response, uint32_t minimum_words) {
  uint32_t words = 0;
  if (!mailbox.call(tag, request, response, &words)) [[unlikely]] return false;
  return words >= minimum_words;
}

}  // namespace

const char* fkms_status_name(FkmsStatus status) {
  switch (status) {
    case FkmsStatus::Ok: return "ok";
    case FkmsStatus::MailboxFailed: return "firmware mailbox call failed";
    case FkmsStatus::NoDisplays: return "firmware reports no displays";
    case FkmsStatus::BadDisplay: return "no such display";
    case FkmsStatus::BadPlane: return "plane not expressible through the firmware";
    case FkmsStatus::ClockTooHigh: return "pixel clock above the display's limit";
    case FkmsStatus::RefreshTooHigh: return "refresh rate above 85 Hz";
    case FkmsStatus::BadMode: return "mode values do not fit or are out of order";
    case FkmsStatus::NotStarted: return "firmware display not started";
    case FkmsStatus::Unsupported: return "not offered by the firmware interface";
  }
  return "?";
}

bool encode_set_plane(const FkmsPlane& p, ArrayView<uint32_t> out) {
  if (out.size() != kSetPlaneWords) [[unlikely]] return false;
  ByteWriter w(words_as_writable_bytes(out));
  w.u8(p.display);
  w.u8(p.plane_id);
  w.u8(p.image_type);
  w.u8(static_cast<uint8_t>(p.layer));
  w.le16(p.width);
  w.le16(p.height);
  w.le16(p.pitch);
  w.le16(p.vpitch);
  w.le32(p.src_x);
  w.le32(p.src_y);
  w.le32(p.src_w);
  w.le32(p.src_h);
  w.le16(static_cast<uint16_t>(p.dst_x));
  w.le16(static_cast<uint16_t>(p.dst_y));
  w.le16(p.dst_w);
  w.le16(p.dst_h);
  w.u8(p.alpha);
  w.u8(p.num_planes);
  w.u8(p.is_vu);
  w.u8(p.color_encoding);
  for (uint32_t address : p.planes) w.le32(address);
  w.le32(p.transform);
  return w.ok() && w.space() == 0;
}

bool decode_set_plane(ArrayView<const uint32_t> words, FkmsPlane* out) {
  if (words.size() != kSetPlaneWords) [[unlikely]] return false;
  ByteReader r(words_as_bytes(words));
  FkmsPlane p;
  p.display = r.u8();
  p.plane_id = r.u8();
  p.image_type = r.u8();
  p.layer = static_cast<int8_t>(r.u8());
  p.width = r.le16();
  p.height = r.le16();
  p.pitch = r.le16();
  p.vpitch = r.le16();
  p.src_x = r.le32();
  p.src_y = r.le32();
  p.src_w = r.le32();
  p.src_h = r.le32();
  p.dst_x = static_cast<int16_t>(r.le16());
  p.dst_y = static_cast<int16_t>(r.le16());
  p.dst_w = r.le16();
  p.dst_h = r.le16();
  p.alpha = r.u8();
  p.num_planes = r.u8();
  p.is_vu = r.u8();
  p.color_encoding = r.u8();
  for (uint32_t& address : p.planes) address = r.le32();
  p.transform = r.le32();
  if (!r.ok() || !r.at_end()) [[unlikely]] return false;
  *out = p;
  return true;
}

bool encode_timings(const FkmsTimings& t, ArrayView<uint32_t> out) {
  if (out.size() != kSetTimingsWords) [[unlikely]] return false;
  ByteWriter w(words_as_writable_bytes(out));
  w.u8(t.display);
  w.u8(0);
  w.le16(t.video_id_code);
  w.le32(t.clock_khz);
  const uint16_t values[] = {t.hdisplay, t.hsync_start, t.hsync_end, t.htotal, t.hskew, t.vdisplay, t.vsync_start, t.vsync_end, t.vtotal, t.vscan};
  for (uint16_t v : values) w.le16(v);
  w.le16(t.vrefresh);
  w.le16(0);
  w.le32(t.flags);
  return w.ok() && w.space() == 0;
}

bool decode_timings(ArrayView<const uint32_t> words, FkmsTimings* out) {
  if (words.size() != kSetTimingsWords) [[unlikely]] return false;
  ByteReader r(words_as_bytes(words));
  FkmsTimings t;
  t.display = r.u8();
  (void)r.u8();
  t.video_id_code = r.le16();
  t.clock_khz = r.le32();
  t.hdisplay = r.le16();
  t.hsync_start = r.le16();
  t.hsync_end = r.le16();
  t.htotal = r.le16();
  t.hskew = r.le16();
  t.vdisplay = r.le16();
  t.vsync_start = r.le16();
  t.vsync_end = r.le16();
  t.vtotal = r.le16();
  t.vscan = r.le16();
  t.vrefresh = r.le16();
  (void)r.le16();
  t.flags = r.le32();
  if (!r.ok() || !r.at_end()) [[unlikely]] return false;
  *out = t;
  return true;
}

Optional<FkmsTimings> timings_of_mode(uint8_t display, const DisplayMode& mode, const FkmsModeOptions& options) {
  const uint32_t refresh = mode_refresh_hz(mode);
  const bool fit = fits16(mode.hdisplay) && fits16(mode.hsync_start) && fits16(mode.hsync_end) && fits16(mode.htotal) && fits16(mode.vdisplay) &&
                   fits16(mode.vsync_start) && fits16(mode.vsync_end) && fits16(mode.vtotal) && fits16(refresh);
  if (!fit || static_cast<uint8_t>(options.aspect) > static_cast<uint8_t>(FkmsAspect::Ratio256x135)) [[unlikely]] return {};
  FkmsTimings t;
  t.display = display;
  t.video_id_code = options.video_id_code;
  t.clock_khz = mode.clock_khz;
  t.hdisplay = static_cast<uint16_t>(mode.hdisplay);
  t.hsync_start = static_cast<uint16_t>(mode.hsync_start);
  t.hsync_end = static_cast<uint16_t>(mode.hsync_end);
  t.htotal = static_cast<uint16_t>(mode.htotal);
  t.vdisplay = static_cast<uint16_t>(mode.vdisplay);
  t.vsync_start = static_cast<uint16_t>(mode.vsync_start);
  t.vsync_end = static_cast<uint16_t>(mode.vsync_end);
  t.vtotal = static_cast<uint16_t>(mode.vtotal);
  t.vrefresh = static_cast<uint16_t>(refresh);
  t.flags = (mode.hsync_negative ? 0 : kFkmsHsyncPositive) | (mode.vsync_negative ? 0 : kFkmsVsyncPositive) | (mode.interlaced ? kFkmsInterlaced : 0) |
            (static_cast<uint32_t>(options.aspect) << kFkmsAspectShift) | (options.limited_range ? kFkmsLimitedRange : 0) |
            (options.dvi ? kFkmsDvi : 0) | (mode.double_clock ? kFkmsDoubleClock : 0);
  return t;
}

Optional<DisplayMode> mode_of_timings(const FkmsTimings& t) {
  if (t.clock_khz == 0) return {};
  DisplayMode mode;
  mode.clock_khz = t.clock_khz;
  mode.hdisplay = t.hdisplay;
  mode.hsync_start = t.hsync_start;
  mode.hsync_end = t.hsync_end;
  mode.htotal = t.htotal;
  mode.vdisplay = t.vdisplay;
  mode.vsync_start = t.vsync_start;
  mode.vsync_end = t.vsync_end;
  mode.vtotal = t.vtotal;
  mode.interlaced = (t.flags & kFkmsInterlaced) != 0;
  mode.double_clock = (t.flags & kFkmsDoubleClock) != 0;
  mode.hsync_negative = (t.flags & kFkmsHsyncPositive) == 0;
  mode.vsync_negative = (t.flags & kFkmsVsyncPositive) == 0;
  if (!mode_is_ordered(mode)) [[unlikely]] return {};
  return mode;
}

Optional<FkmsPlane> fkms_plane_of(uint8_t display, uint8_t plane_id, const PlaneState& state, uint32_t zpos, FkmsStatus* status) {
  *status = FkmsStatus::BadPlane;
  if (plane_id >= kFkmsPlanesPerDisplay || zpos > 127) [[unlikely]] return {};
  const Optional<FormatInfo> format = format_info(state.format, Generation::Gen5);
  if (!format) [[unlikely]] return {};
  const uint8_t type = image_type(state);
  if (type == 0) [[unlikely]] return {};
  const uint32_t pitch = state.layout == Layout::Sand128 ? state.sand_height : state.pitch[0];
  const bool fit = fits16(state.fb_width) && fits16(state.fb_height) && fits16(pitch) && fits_s16(state.crtc_x) && fits_s16(state.crtc_y) &&
                   fits16(state.crtc_w) && fits16(state.crtc_h);
  if (!fit) [[unlikely]] return {};
  uint8_t encoding = fkms_encoding::kBt601Limited;
  if (format->yuv) {
    const Optional<uint8_t> code = encoding_code(state.encoding, state.range);
    if (!code) [[unlikely]] return {};
    encoding = *code;
  }
  FkmsPlane p;
  for (uint32_t i = 0; i < format->planes; ++i) {
    if (state.address[i] > UINT32_MAX) [[unlikely]] return {};
    p.planes[i] = static_cast<uint32_t>(state.address[i]);
  }
  p.display = display;
  p.plane_id = plane_id;
  p.image_type = type;
  p.layer = zpos == 0 ? int8_t{-127} : static_cast<int8_t>(zpos);
  p.width = static_cast<uint16_t>(state.fb_width);
  p.height = static_cast<uint16_t>(state.fb_height);
  p.pitch = static_cast<uint16_t>(pitch);
  p.vpitch = 0;
  p.src_x = state.src_x;
  p.src_y = state.src_y;
  p.src_w = state.src_w;
  p.src_h = state.src_h;
  p.dst_x = static_cast<int16_t>(state.crtc_x);
  p.dst_y = static_cast<int16_t>(state.crtc_y);
  p.dst_w = static_cast<uint16_t>(state.crtc_w);
  p.dst_h = static_cast<uint16_t>(state.crtc_h);
  p.alpha = static_cast<uint8_t>(state.alpha >> 8);
  p.num_planes = format->planes;
  p.is_vu = state.format == table::Format::Nv21 || state.format == table::Format::Yvu420;
  p.color_encoding = encoding;
  p.transform = state.reflect_x && state.reflect_y ? kFkmsRotate180
                                                   : (state.reflect_x ? kFkmsFlipHorizontal : 0) | (state.reflect_y ? kFkmsFlipVertical : 0);
  *status = FkmsStatus::Ok;
  return p;
}

// --- FirmwareKms

FkmsStatus FirmwareKms::start() {
  started_ = false;
  count_ = 0;
  // 1. An error from GET_NUM_DISPLAYS means an old firmware with one display.
  uint32_t number[1] = {};
  uint32_t count = 1;
  if (call_words(mailbox_, kTagFbGetNumDisplays, ArrayView<const uint32_t>(), number, 1)) count = number[0];
  if (count == 0) [[unlikely]] return FkmsStatus::NoDisplays;
  if (count > kFkmsMaxDisplays) count = kFkmsMaxDisplays;
  uint32_t config[2] = {};
  if (!call_words(mailbox_, kTagGetDisplayCfg, ArrayView<const uint32_t>(), config, 2)) [[unlikely]] return FkmsStatus::MailboxFailed;
  max_clock_hz_[0] = config[0];
  max_clock_hz_[1] = config[1];
  // 2. The id of each index. A failed call keeps the index as the id, as the Raspberry Pi kernel does.
  for (uint32_t index = 0; index < count; ++index) {
    const uint32_t request[1] = {index};
    uint32_t answer[1] = {};
    uint32_t id = index;
    if (call_words(mailbox_, kTagFbGetDisplayId, request, answer, 1)) id = answer[0];
    if (id >= kFkmsDisplayIdCount) [[unlikely]] return FkmsStatus::MailboxFailed;   // untrusted: no such display id
    for (uint32_t before = 0; before < index; ++before)
      if (ids_[before] == id) [[unlikely]] return FkmsStatus::MailboxFailed;      // two indices naming one display
    ids_[index] = static_cast<uint8_t>(id);
  }
  count_ = count;
  // 3. Blank the firmware's console on each display. Best effort: a failure leaves the console visible under the planes.
  for (uint32_t index = 0; index < count_; ++index) (void)blank(index, true);
  // Section 5 step 1.
  if (smi_ && smi_->length() >= kSmiDsw1 + 4) smi_->write32(kSmiCs, 0);
  started_ = true;
  return FkmsStatus::Ok;
}

Optional<uint8_t> FirmwareKms::display_id(uint32_t index) const {
  if (index >= count_) return {};
  return ids_[index];
}

Optional<uint32_t> FirmwareKms::index_of(uint8_t display) const {
  for (uint32_t index = 0; index < count_; ++index)
    if (ids_[index] == display) return index;
  return {};
}

uint32_t FirmwareKms::max_pixel_clock_hz(uint8_t display) const {
  if (display == static_cast<uint8_t>(FkmsDisplay::Hdmi0)) return max_clock_hz_[0];
  if (display == static_cast<uint8_t>(FkmsDisplay::Hdmi1)) return max_clock_hz_[1];
  return 0;
}

bool FirmwareKms::handle_interrupt(uint32_t* displays) {
  *displays = 0;
  const uint32_t all = count_ >= 32 ? ~uint32_t{0} : (uint32_t{1} << count_) - 1;
  uint32_t mask = 0;
  if (!smi_) {
    // BCM2712: every interrupt is a vblank of every display.
    mask = all;
  } else {
    if (smi_->length() < kSmiDsw1 + 4) [[unlikely]] return false;
    if ((smi_->read32(kSmiCs) & kSmiCsInterrupts) == 0) return false;
    smi_->write32(kSmiCs, 0);
    const uint32_t dsw0 = smi_->read32(kSmiDsw0);
    if ((dsw0 & 0xffff0000) != kSmiDswMagic) {
      mask = all;   // an old firmware: no per-display word
    } else {
      if (dsw0 & 1) {
        smi_->write32(kSmiDsw0, kSmiDswMagic);
        mask |= 1;
      }
      if (count_ > 1) {
        const uint32_t dsw1 = smi_->read32(kSmiDsw1);
        if (dsw1 & 1) {
          smi_->write32(kSmiDsw1, kSmiDswMagic);
          mask |= 2;
        }
      }
    }
  }
  mask &= all;
  for (uint32_t index = 0; index < count_; ++index)
    if (mask & (uint32_t{1} << index)) __atomic_fetch_add(&vblanks_[index], 1, __ATOMIC_RELEASE);
  *displays = mask;
  return true;
}

FkmsStatus FirmwareKms::fixed_mode(uint8_t display, Optional<DisplayMode>* mode) {
  mode->reset();
  if (!started_) [[unlikely]] return FkmsStatus::NotStarted;
  if (!index_of(display)) [[unlikely]] return FkmsStatus::BadDisplay;
  FkmsTimings request;
  request.display = display;
  uint32_t words[kSetTimingsWords] = {};
  if (!encode_timings(request, words)) [[unlikely]] return FkmsStatus::BadMode;
  uint32_t answer[kSetTimingsWords] = {};
  if (!call_words(mailbox_, kTagGetDisplayTiming, words, answer, kSetTimingsWords)) [[unlikely]] return FkmsStatus::MailboxFailed;
  FkmsTimings timings;
  if (!decode_timings(answer, &timings)) [[unlikely]] return FkmsStatus::MailboxFailed;
  if (timings.clock_khz == 0) return FkmsStatus::Ok;   // no fixed mode: the EDID decides
  *mode = mode_of_timings(timings);
  if (!*mode) [[unlikely]] return FkmsStatus::BadMode;
  return FkmsStatus::Ok;
}

FkmsStatus FirmwareKms::read_edid_block(uint8_t display, uint32_t block, ByteView out) {
  if (!started_) [[unlikely]] return FkmsStatus::NotStarted;
  if (!index_of(display)) [[unlikely]] return FkmsStatus::BadDisplay;
  if (out.size() != kEdidBlockBytes) [[unlikely]] return FkmsStatus::BadMode;
  constexpr uint32_t kWords = 2 + kEdidBlockBytes / 4;
  uint32_t request[kWords] = {};
  request[0] = block;
  request[1] = display;
  uint32_t answer[kWords] = {};
  if (!call_words(mailbox_, kTagGetEdidBlockDisplay, request, answer, kWords)) [[unlikely]] return FkmsStatus::MailboxFailed;
  if (answer[0] != block) [[unlikely]] return FkmsStatus::MailboxFailed;
  return out.copy_from(words_as_bytes(ArrayView<const uint32_t>(answer + 2, kEdidBlockBytes / 4))) ? FkmsStatus::Ok : FkmsStatus::MailboxFailed;
}

FkmsStatus FirmwareKms::check_mode(uint8_t display, const DisplayMode& mode) const {
  if (!started_) [[unlikely]] return FkmsStatus::NotStarted;
  if (!index_of(display)) [[unlikely]] return FkmsStatus::BadDisplay;
  if (!mode_is_ordered(mode) || !timings_of_mode(display, mode, FkmsModeOptions())) [[unlikely]] return FkmsStatus::BadMode;
  const uint32_t limit = max_pixel_clock_hz(display);
  if (limit != 0 && uint64_t{mode.clock_khz} * 1000 > limit) [[unlikely]] return FkmsStatus::ClockTooHigh;
  if (mode_refresh_hz(mode) > kFkmsMaxRefreshHz) [[unlikely]] return FkmsStatus::RefreshTooHigh;
  return FkmsStatus::Ok;
}

FkmsStatus FirmwareKms::enable(uint8_t display, const DisplayMode& mode, const FkmsModeOptions& options) {
  const FkmsStatus checked = check_mode(display, mode);
  if (checked != FkmsStatus::Ok) [[unlikely]] return checked;
  const Optional<FkmsTimings> timings = timings_of_mode(display, mode, options);
  if (!timings) [[unlikely]] return FkmsStatus::BadMode;
  uint32_t words[kSetTimingsWords] = {};
  if (!encode_timings(*timings, words)) [[unlikely]] return FkmsStatus::BadMode;
  if (!mailbox_.call(kTagSetTiming, words, ArrayView<uint32_t>())) [[unlikely]] return FkmsStatus::MailboxFailed;
  if (!power(display, true)) [[unlikely]] return FkmsStatus::MailboxFailed;
  return FkmsStatus::Ok;
}

FkmsStatus FirmwareKms::disable(uint8_t display) {
  if (!started_) [[unlikely]] return FkmsStatus::NotStarted;
  if (!index_of(display)) [[unlikely]] return FkmsStatus::BadDisplay;
  FkmsStatus status = power(display, false) ? FkmsStatus::Ok : FkmsStatus::MailboxFailed;
  for (uint8_t plane = 0; plane < kFkmsPlanesPerDisplay; ++plane) {
    const FkmsStatus blanked = set_plane(display, plane, nullptr, 0);
    if (status == FkmsStatus::Ok) status = blanked;
  }
  return status;
}

FkmsStatus FirmwareKms::set_plane(uint8_t display, uint8_t plane_id, const PlaneState* state, uint32_t zpos) {
  if (!started_) [[unlikely]] return FkmsStatus::NotStarted;
  if (!index_of(display)) [[unlikely]] return FkmsStatus::BadDisplay;
  if (plane_id >= kFkmsPlanesPerDisplay) [[unlikely]] return FkmsStatus::BadPlane;
  FkmsPlane plane;
  plane.display = display;
  plane.plane_id = plane_id;
  if (state) {
    FkmsStatus status = FkmsStatus::Ok;
    const Optional<FkmsPlane> built = fkms_plane_of(display, plane_id, *state, zpos, &status);
    if (!built) [[unlikely]] return status;
    plane = *built;
  }
  uint32_t words[kSetPlaneWords] = {};
  if (!encode_set_plane(plane, words)) [[unlikely]] return FkmsStatus::BadPlane;
  return mailbox_.call(kTagSetPlane, words, ArrayView<uint32_t>()) ? FkmsStatus::Ok : FkmsStatus::MailboxFailed;
}

bool FirmwareKms::blank(uint32_t index, bool on) {
  uint32_t number[1] = {index};
  uint32_t state[1] = {on ? 1u : 0u};
  VcTag tags[2];
  tags[0].id = kTagFbSetDisplayNum;
  tags[0].values = number;
  tags[1].id = kTagFbBlank;
  tags[1].values = state;
  return mailbox_.transact(tags);
}

bool FirmwareKms::power(uint8_t display, bool on) {
  const uint32_t request[2] = {display, on ? 1u : 0u};
  return mailbox_.call(kTagSetDisplayPower, request, ArrayView<uint32_t>());
}

}  // namespace hardware::vc4_display
