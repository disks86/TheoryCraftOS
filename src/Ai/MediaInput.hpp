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

// What a picture or sound file becomes before a MediaEncoder takes it: squares of pixels, or the loudness of bands of pitch over time, with the words a family of
// models wants to read around each of them.
#pragma once
#include "Ai/MediaEncoder.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace ai {

struct MediaPart {
  explicit MediaPart(allocators::IAllocator& a) : before(a), after(a) {}
  String before, after;      // what the model reads in front of it and behind it; marks of its own in them are meant as such
  UniquePointer<ByteBuffer> data;      // a picture: side * side pixels, 32 bits each (0xFFRRGGBB). Sound: frames * bands floats
  uint32_t frames = 0;       // of sound
  uint32_t tokens = 0;       // the places it takes

  ArrayView<const uint32_t> pixels() const { return view().cast<const uint32_t>(); }
  ArrayView<const float> bands() const { return view().cast<const float>(); }
  // Room for the data, not yet written. Empty if there is not enough memory.
  ByteView make_data(uint64_t bytes) {
    data = UniquePointer<ByteBuffer>::make(before.allocator(), before.allocator());
    return data && data->append_unwritten(bytes) ? data->writable_view() : ByteView();
  }

 private:
  ConstByteView view() const { return data ? data->view() : ConstByteView(); }
};

using MediaParts = List<UniquePointer<MediaPart>>;

constexpr uint64_t kMaxSoundSeconds = 1800;      // what is behind that is not listened to

// `file` is a picture or a sound file in any format the system reads. False with *error (plain words).
[[nodiscard]] bool prepare_picture(ConstByteView file, const MediaShape& shape, MediaParts* out, String* error);
[[nodiscard]] bool prepare_sound(ConstByteView file, const MediaShape& shape, MediaParts* out, String* error);

// For the tests: how loud `samples` (16000 a second) are in each of `bands` bands, for each hundredth of a second: a frame's numbers together, as Whisper was
// trained with them. `out` has samples.size() / 160 * bands numbers (a last piece of less than 160 samples is left out).
[[nodiscard]] bool sound_bands(ArrayView<const float> samples, uint32_t bands, ArrayView<float> out, allocators::IAllocator& allocator);
// `from` (width * height pixels) as a picture of `to_width` * `to_height`, smoothly. `sharp`: with Lanczos' filter, else with a triangle.
[[nodiscard]] bool scale_picture(ArrayView<const uint32_t> from, uint32_t width, uint32_t height, ArrayView<uint32_t> to, uint32_t to_width, uint32_t to_height, bool sharp, allocators::IAllocator& allocator);

}  // namespace ai
