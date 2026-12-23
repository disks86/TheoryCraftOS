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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"

namespace hardware::nv_tegra {

namespace {

uint8_t byte_at(const NvTegraInfoframe& frame, uint32_t index) {
  return index < frame.size ? frame.bytes[index] : 0;
}

}  // namespace

Optional<NvTegraInfoframe> make_infoframe(uint8_t type, uint8_t version, ConstByteView data) {
  if (data.size() > kInfoframeMaxData) [[unlikely]] return Optional<NvTegraInfoframe>();
  NvTegraInfoframe frame;
  frame.bytes[0] = type;
  frame.bytes[1] = version;
  frame.bytes[2] = static_cast<uint8_t>(data.size());
  ByteView payload = ByteView(frame.bytes).subview(4, data.size());
  (void)payload.copy_from(data);
  frame.size = 4 + static_cast<uint32_t>(data.size());
  uint32_t sum = 0;
  for (uint32_t i = 0; i < frame.size; ++i) sum += frame.bytes[i];
  frame.bytes[3] = static_cast<uint8_t>(0x100 - (sum & 0xFF));
  return frame;
}

bool infoframe_checksum_ok(const NvTegraInfoframe& frame) {
  uint32_t sum = 0;
  for (uint32_t i = 0; i < frame.size && i < sizeof(frame.bytes); ++i) sum += frame.bytes[i];
  return (sum & 0xFF) == 0;
}

uint32_t infoframe_header_word(const NvTegraInfoframe& frame) {
  return static_cast<uint32_t>(byte_at(frame, 0)) | static_cast<uint32_t>(byte_at(frame, 1)) << 8 | static_cast<uint32_t>(byte_at(frame, 2)) << 16;
}

uint32_t infoframe_subpacks(const NvTegraInfoframe& frame) {
  return frame.size > 3 ? (frame.size - 3 + 6) / 7 : 0;
}

uint32_t infoframe_subpack_low(const NvTegraInfoframe& frame, uint32_t k) {
  const uint32_t base = 3 + 7 * k;
  return static_cast<uint32_t>(byte_at(frame, base)) | static_cast<uint32_t>(byte_at(frame, base + 1)) << 8 |
         static_cast<uint32_t>(byte_at(frame, base + 2)) << 16 | static_cast<uint32_t>(byte_at(frame, base + 3)) << 24;
}

uint32_t infoframe_subpack_high(const NvTegraInfoframe& frame, uint32_t k) {
  const uint32_t base = 3 + 7 * k + 4;
  return static_cast<uint32_t>(byte_at(frame, base)) | static_cast<uint32_t>(byte_at(frame, base + 1)) << 8 |
         static_cast<uint32_t>(byte_at(frame, base + 2)) << 16;
}

NvTegraInfoframe avi_infoframe(const NvTegraMode& mode, uint8_t picture_aspect) {
  HdmiMode m;
  m.clock_khz = mode.clock_khz;
  m.hdisplay = mode.hdisplay;
  m.vdisplay = mode.vdisplay;
  m.htotal = mode.htotal;
  m.vtotal = mode.vtotal;
  m.interlaced = mode.interlaced;
  m.picture_aspect = picture_aspect;
  NvTegraInfoframe frame;
  static_assert(Hdmi::kAviBytes <= sizeof(frame.bytes));
  Hdmi::avi_infoframe(m, ByteView(frame.bytes).first(Hdmi::kAviBytes));
  frame.size = Hdmi::kAviBytes;
  return frame;
}

NvTegraInfoframe audio_infoframe(uint32_t channels) {
  uint8_t data[10] = {};
  // PB1: CT (7:4) 0 = refer to the stream header, CC (2:0) = channels - 1.
  data[0] = channels > 0 && channels <= 8 ? static_cast<uint8_t>((channels - 1) & 7) : 0;
  // A 10-byte payload always fits (kInfoframeMaxData is 27).
  return make_infoframe(0x84, 1, ConstByteView(data)).value();
}

NvTegraInfoframe stereo_vendor_infoframe() {
  static constexpr uint8_t kData[5] = {0x03, 0x0C, 0x00, 0x40, 0x00};
  return make_infoframe(0x81, 1, ConstByteView(kData)).value();
}

}  // namespace hardware::nv_tegra
