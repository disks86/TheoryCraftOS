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

#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/VideoCodec/VideoFrameBuffer.hpp"
#include "Hardware/VideoCodec/VideoTypes.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {

// A Theora video decoder on the CPU (port of libtheora's decoder, BSD-3-Clause). `configure` takes the three headers
// (identification, comment, setup) each preceded by a 4-byte little-endian length; `decode` takes one Theora frame
// packet. Pictures come out as 8-bit limited-range I420, cropped to the displayable picture and converted to 4:2:0
// when the stream is 4:2:2 or 4:4:4, at most one per packet (none for a duplicate frame).
class TheoraDecoder {
 public:
  explicit TheoraDecoder(allocators::IAllocator& allocator) : allocator_(allocator), out_(allocator) {}
  ~TheoraDecoder();
  TheoraDecoder(const TheoraDecoder&) = delete;
  TheoraDecoder& operator=(const TheoraDecoder&) = delete;

  bool configure(ConstByteView config);
  bool decode(ConstByteView packet, int64_t pts_us);
  bool receive(VideoFrame* frame);
  void flush() {}
  void reset();
  VideoFormat output_format() const { return format_; }
  bool ready() const { return pending_; }

 private:
  class Impl;
  allocators::IAllocator& allocator_;
  UniquePointer<Impl> impl_;
  VideoFrameBuffer out_;
  VideoFormat format_;
  int64_t pts_ = 0;
  bool pending_ = false;
};

}  // namespace hardware
