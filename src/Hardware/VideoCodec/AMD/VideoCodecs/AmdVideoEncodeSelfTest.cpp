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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeSelfTest.hpp"

namespace hardware::amd_video {

const char* encode_enable_name(EncodeEnable result) {
  switch (result) {
    case EncodeEnable::Enabled: return "enabled";
    case EncodeEnable::BadConfig: return "bad configuration";
    case EncodeEnable::NoMemory: return "out of memory";
    case EncodeEnable::NoEncode: return "no encoding a session here runs on this chip";
    case EncodeEnable::TestFailed: return "self-test failed";
    case EncodeEnable::EngineFailed: return "engine failed";
  }
  return "unknown";
}


void paint_encode_test_picture(VideoFrameBuffer& frame, uint32_t width, uint32_t height, uint32_t index) {
  const ByteView y = frame.plane(0), u = frame.plane(1), v = frame.plane(2);
  const uint32_t left = 10 + index * 2, top = 8 + index;
  for (uint32_t row = 0; row < height; ++row) {
    for (uint32_t col = 0; col < width; ++col) {
      const bool inside = (col - left < 16u) & (row - top < 16u);
      const uint32_t ramp = 32 + col * 2 + row;
      const uint32_t square = 220 - (col - left) * 4;
      y[uint64_t{row} * width + col] = static_cast<uint8_t>(inside ? square : ramp);
    }
  }
  const uint32_t cw = width / 2, ch = height / 2;
  for (uint32_t row = 0; row < ch; ++row) {
    for (uint32_t col = 0; col < cw; ++col) {
      u[uint64_t{row} * cw + col] = static_cast<uint8_t>(100 + col + index);
      v[uint64_t{row} * cw + col] = static_cast<uint8_t>(150 - row);
    }
  }
}

uint64_t encode_luma_error(const VideoFrame& source, const VideoFrame& decoded, uint32_t width, uint32_t height) {
  uint64_t sum = 0;
  for (uint32_t row = 0; row < height; ++row) {
    for (uint32_t col = 0; col < width; ++col) {
      const int32_t s = source.plane[0][uint64_t{row} * source.stride[0] + col];
      const int32_t expected = decoded.limited_range ? 16 + (s * 219 + 127) / 255 : s;
      const int32_t d = expected - int32_t{decoded.plane[0][uint64_t{row} * decoded.stride[0] + col]};
      sum += static_cast<uint64_t>(d * d);
    }
  }
  return sum / (uint64_t{width} * height);
}

}  // namespace hardware::amd_video
