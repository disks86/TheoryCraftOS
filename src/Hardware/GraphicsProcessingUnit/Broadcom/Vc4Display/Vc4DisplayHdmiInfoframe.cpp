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

#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"

namespace hardware::vc4_display {

namespace {

void finish(Infoframe& frame, uint8_t type, uint8_t version, uint8_t length) {
  frame.bytes[0] = type;
  frame.bytes[1] = version;
  frame.bytes[2] = length;
  frame.bytes[3] = 0;
  frame.size = static_cast<uint8_t>(4 + length);
  uint8_t sum = 0;
  for (uint32_t i = 0; i < frame.size; ++i) sum = static_cast<uint8_t>(sum + frame.bytes[i]);
  frame.bytes[3] = static_cast<uint8_t>(0 - sum);
}

void put16(Infoframe& frame, uint32_t at, uint16_t value) {
  frame.bytes[at] = static_cast<uint8_t>(value);
  frame.bytes[at + 1] = static_cast<uint8_t>(value >> 8);
}

void put_text(Infoframe& frame, uint32_t at, uint32_t room, const char* text) {
  for (uint32_t i = 0; i < room && text && text[i] != 0; ++i) frame.bytes[at + i] = static_cast<uint8_t>(text[i]);
}

// AVI fields (CTA-861 PB1..PB5).
constexpr uint8_t kAviYRgb = 0, kAviYYcc422 = 1, kAviYYcc444 = 2;
constexpr uint8_t kAviC601 = 1, kAviC709 = 2, kAviCExtended = 3;
constexpr uint8_t kAviEcBt2020 = 6;
constexpr uint8_t kAviQLimited = 1, kAviQFull = 2;
constexpr uint8_t kAviYqFull = 1;
constexpr uint8_t kSpdSourcePcGeneral = 0x09;

}  // namespace

void avi_infoframe(const DisplayMode& mode, const HdmiOutput& output, Infoframe& out) {
  HdmiMode shared;
  shared.clock_khz = mode.clock_khz;
  shared.hdisplay = mode.hdisplay;
  shared.vdisplay = mode.vdisplay;
  shared.htotal = mode.htotal;
  shared.vtotal = mode.vtotal;
  shared.interlaced = mode.interlaced;
  shared.double_clock = mode.double_clock;
  Infoframe frame;
  Hdmi::avi_infoframe(shared, ByteView(frame.bytes, Hdmi::kAviBytes));
  const uint8_t length = frame.bytes[2];
  // PB1: Y in bits [6:5].
  const uint8_t y = output.format == HdmiFormat::Rgb ? kAviYRgb : (output.format == HdmiFormat::Yuv422 ? kAviYYcc422 : kAviYYcc444);
  frame.bytes[4] = static_cast<uint8_t>((frame.bytes[4] & ~0x60) | (y << 5));
  // PB2 C [7:6] and PB3 EC [6:4]: colorimetry is stated for YCbCr output, and for BT.2020 also with RGB.
  uint8_t c = 0, ec = 0;
  if (output.colorimetry == HdmiColorimetry::Bt2020) {
    c = kAviCExtended;
    ec = kAviEcBt2020;
  } else if (output.format != HdmiFormat::Rgb) {
    c = output.colorimetry == HdmiColorimetry::Bt601 ? kAviC601 : kAviC709;
  }
  frame.bytes[5] = static_cast<uint8_t>((frame.bytes[5] & ~0xc0) | (c << 6));
  // PB3 Q [3:2]: the RGB range, only when the sink lets the source say it.
  const uint8_t q = (output.format == HdmiFormat::Rgb && output.rgb_quant_selectable) ? (output.limited_range ? kAviQLimited : kAviQFull) : 0;
  frame.bytes[6] = static_cast<uint8_t>((frame.bytes[6] & ~0x7c) | (ec << 4) | (q << 2));
  // PB4: a mode sent with an HDMI VIC carries VIC 0 in the AVI frame.
  if (output.hdmi_vic != 0) frame.bytes[7] = 0;
  // PB5 YQ [7:6] for YCbCr: limited (0) or full (1).
  const uint8_t yq = (output.format != HdmiFormat::Rgb && !output.limited_range) ? kAviYqFull : 0;
  frame.bytes[8] = static_cast<uint8_t>((frame.bytes[8] & ~0xc0) | (yq << 6));
  finish(frame, kInfoframeAvi, frame.bytes[1], length);
  out = frame;
}

bool hdmi_vendor_infoframe(uint8_t hdmi_vic, Infoframe& out) {
  if (hdmi_vic < 1 || hdmi_vic > 4) [[unlikely]] return false;
  Infoframe frame;
  frame.bytes[4] = 0x03;           // IEEE OUI 00-0C-03, least significant byte first
  frame.bytes[5] = 0x0c;
  frame.bytes[6] = 0x00;
  frame.bytes[7] = 1u << 5;        // HDMI_Video_Format 1: extended resolution
  frame.bytes[8] = hdmi_vic;
  finish(frame, kInfoframeVendor, 1, 5);
  out = frame;
  return true;
}

void spd_infoframe(const char* vendor, const char* product, Infoframe& out) {
  Infoframe frame;
  put_text(frame, 4, 8, vendor);
  put_text(frame, 12, 16, product);
  frame.bytes[28] = kSpdSourcePcGeneral;
  finish(frame, kInfoframeSpd, 1, 25);
  out = frame;
}

bool audio_infoframe(uint32_t channels, uint8_t channel_allocation, Infoframe& out) {
  if (channels < 1 || channels > 8) [[unlikely]] return false;
  Infoframe frame;
  frame.bytes[4] = static_cast<uint8_t>(channels - 1);   // CT 0 (stream header), CC
  frame.bytes[7] = channel_allocation;
  finish(frame, kInfoframeAudio, 1, 10);
  out = frame;
  return true;
}

bool drm_infoframe(const HdrMetadata& metadata, Infoframe& out) {
  if (metadata.eotf > 7) [[unlikely]] return false;
  Infoframe frame;
  frame.bytes[4] = metadata.eotf;
  frame.bytes[5] = 0;   // static metadata descriptor 1
  for (uint32_t i = 0; i < 3; ++i) {
    put16(frame, 6 + i * 4, metadata.primaries_x[i]);
    put16(frame, 8 + i * 4, metadata.primaries_y[i]);
  }
  put16(frame, 18, metadata.white_x);
  put16(frame, 20, metadata.white_y);
  put16(frame, 22, metadata.max_mastering_luminance);
  put16(frame, 24, metadata.min_mastering_luminance);
  put16(frame, 26, metadata.max_cll);
  put16(frame, 28, metadata.max_fall);
  finish(frame, kInfoframeDrm, 1, 26);
  out = frame;
  return true;
}

uint32_t pack_infoframe(const Infoframe& frame, uint32_t (&words)[kPacketSlotWords]) {
  for (uint32_t& w : words) w = 0;
  const uint32_t size = frame.size <= kInfoframeMaxBytes ? frame.size : kInfoframeMaxBytes;
  uint32_t word = 0;
  for (uint32_t at = 0; at < size && word < kPacketSlotWords; at += 7) {
    uint32_t low = 0, high = 0;
    for (uint32_t i = 0; i < 3 && at + i < size; ++i) low |= uint32_t{frame.bytes[at + i]} << (8 * i);
    for (uint32_t i = 3; i < 7 && at + i < size; ++i) high |= uint32_t{frame.bytes[at + i]} << (8 * (i - 3));
    words[word++] = low;
    if (at + 3 < size && word < kPacketSlotWords) words[word++] = high;
  }
  return word;
}

bool infoframe_checksum_ok(const Infoframe& frame) {
  uint8_t sum = 0;
  for (uint32_t i = 0; i < frame.size && i < kInfoframeMaxBytes; ++i) sum = static_cast<uint8_t>(sum + frame.bytes[i]);
  return sum == 0;
}

}  // namespace hardware::vc4_display
