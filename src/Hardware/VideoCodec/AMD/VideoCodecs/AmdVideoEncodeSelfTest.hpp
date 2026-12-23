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

// What the VCE and VCN encode engines share: the result of enabling one, and the pictures of their self-tests
// (docs/Hardware/AMD/VideoCodecs.md 18 item 11: encode, decode the result, compare).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Hardware/VideoCodec/VideoTypes.hpp"

namespace hardware::amd_video {

// What came of enabling an encode engine (VCE or VCN).
enum class EncodeEnable : uint8_t {
  Enabled,        // encoding runs on the engine
  BadConfig,      // no encoder on the chip, no ring or one of the wrong flavor, or no usable work memory
  NoMemory,
  NoEncode,       // the capability table lists no encoding a session here runs
  TestFailed,     // the self-test failed with the engine still answering: sessions stay on the CPU
  EngineFailed,   // a job of the self-test never finished: the ring is wedged, sessions stay on the CPU
};
const char* encode_enable_name(EncodeEnable result);

// Picture `index` of a self-test into an I420 frame of `width` x `height`: a horizontal and vertical luma gradient with a 16 x 16 square
// that moves two samples right and one down per picture (so that the P pictures have motion to code), and smooth chroma ramps.
void paint_encode_test_picture(VideoFrameBuffer& frame, uint32_t width, uint32_t height, uint32_t index);

// Mean squared error of the luma between a full-range source and a decoded picture (the source taken to limited range when the decoded
// picture is limited).
uint64_t encode_luma_error(const VideoFrame& source, const VideoFrame& decoded, uint32_t width, uint32_t height);

}  // namespace hardware::amd_video
