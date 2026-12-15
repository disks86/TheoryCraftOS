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

#include "Ai/MediaInput.hpp"
#include "Math/FloatMath.hpp"
#include "Media/AudioCodecs.hpp"
#include "Media/ImageCodecs.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/Move.hpp"

namespace ai {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kRate = 16000, kHop = 160, kWindow = 400, kTones = kWindow / 2 + 1;

template <class T>
class Room {
 public:
  Room(allocators::IAllocator& allocator, uint64_t count) : allocator_(allocator), view_(allocate_view<T>(allocator, count, 64)) {}
  ~Room() { release_view(allocator_, view_); }
  Room(const Room&) = delete;
  Room& operator=(const Room&) = delete;
  explicit operator bool() const { return !view_.empty(); }
  ArrayView<T> view() const { return view_; }

 private:
  allocators::IAllocator& allocator_;
  ArrayView<T> view_;
};

bool no_memory(String* error) {
  (void)error->assign("There is not enough memory for this picture or recording.");
  return false;
}

// --- Pictures ---------------------------------------------------------------

double sinc(double x) { return x == 0 ? 1 : fmath::sin(kPi * x) / (kPi * x); }
double filter_at(double x, bool sharp) {
  const double size = x < 0 ? -x : x;
  if (sharp) return size < 3 ? sinc(size) * sinc(size / 3) : 0;
  return size < 1 ? 1 - size : 0;
}

// Which pixels of a row of `from` go into each pixel of one of `to`, and in what shares. Going down in size, the filter is as much wider.
struct Shares {
  Shares(allocators::IAllocator& a, uint32_t from, uint32_t to, bool sharp)
      : scale(static_cast<double>(from) / to), reach((sharp ? 3 : 1) * (scale > 1 ? scale : 1)), width(static_cast<uint32_t>(reach) * 2 + 3), first(a, to), share(a, uint64_t{to} * width) {
    if (!first || !share) return;
    const double squeeze = scale > 1 ? scale : 1;
    for (uint32_t i = 0; i < to; ++i) {
      const double middle = (i + 0.5) * scale;
      const int64_t start = static_cast<int64_t>(middle - reach);      // (below 0 it is rounded towards 0: that is where the picture begins)
      const uint32_t begin = start > 0 ? static_cast<uint32_t>(start) : 0;
      const ArrayView<float> mine = share.view().subview(uint64_t{i} * width, width);
      double sum = 0;
      for (uint32_t k = 0; k < width; ++k) sum += begin + k < from ? filter_at((begin + k + 0.5 - middle) / squeeze, sharp) : 0;
      for (uint32_t k = 0; k < width; ++k) mine[k] = begin + k < from ? static_cast<float>(filter_at((begin + k + 0.5 - middle) / squeeze, sharp) / sum) : 0;
      first.view()[i] = begin;
    }
  }
  explicit operator bool() const { return first && share; }
  double scale, reach;
  uint32_t width;
  Room<uint32_t> first;
  Room<float> share;
};

uint32_t to_byte(float f) { return static_cast<uint32_t>(f < 0 ? 0 : f > 255 ? 255 : f + 0.5f); }

// A file's picture on white, without transparency.
bool read_picture(ConstByteView file, media::Image* out, String* error) {
  if (!media::decode_image(file, out)) {
    (void)error->assign("The picture cannot be read: it is damaged, or of a kind that is not supported.");
    return false;
  }
  for (uint32_t& p : out->frame(0)) {
    const uint32_t a = p >> 24, white = (255 - a) * 255;
    const auto mix = [&](uint32_t shift) { return ((p >> shift & 255) * a + white + 127) / 255 << shift; };
    p = a == 255 ? p : 0xFF000000u | mix(16) | mix(8) | mix(0);
  }
  return true;
}

// The squares' rows and columns as Idefics 3 and SmolVLM are told about them.
bool add_square(ArrayView<const uint32_t> picture, uint32_t width, uint32_t x, uint32_t y, const MediaShape& s, MediaPart* part) {
  part->tokens = s.tokens();
  if (!part->data.append_unwritten(uint64_t{s.side} * s.side * 4)) [[unlikely]] return false;
  const ArrayView<uint32_t> to = part->data.writable_view().cast<uint32_t>();
  for (uint32_t row = 0; row < s.side; ++row)
    if (!to.subview(uint64_t{row} * s.side, s.side).copy_from(picture.subview(uint64_t{y + row} * width + x, s.side))) [[unlikely]] return false;
  return true;
}

// --- Sound ------------------------------------------------------------------

// The file's sound as one channel with kRate samples a second.
bool read_sound(ConstByteView file, List<float>* out, String* error) {
  allocators::IAllocator& a = error->allocator();
  media::AudioData audio(a);
  if (!media::decode_audio(file, &audio) || audio.empty()) {
    (void)error->assign("The recording cannot be read: it is damaged, or of a kind that is not supported.");
    return false;
  }
  const uint32_t rate = audio.format().sample_rate, channels = audio.format().channels;
  const ArrayView<const int16_t> samples = audio.samples();
  if (rate == 0 || channels == 0) [[unlikely]] return no_memory(error);
  const uint64_t most = uint64_t{rate} * kMaxSoundSeconds, frames = audio.frame_count() < most ? audio.frame_count() : most;
  const auto at = [&](uint64_t i) {
    float sum = 0;
    for (uint32_t c = 0; c < channels; ++c) sum += samples[i * channels + c];
    return sum / (32768.0f * static_cast<float>(channels));
  };
  const uint64_t count = frames * kRate / rate;
  if (!out->reserve(count)) [[unlikely]] return no_memory(error);
  if (rate == kRate) {
    for (uint64_t i = 0; i < count; ++i)
      if (!out->push_back(at(i))) [[unlikely]] return no_memory(error);
    return true;
  }
  // Each new sample from the old ones around it, weighed by sin(x)/x under a smooth window. What is above half the lower of the two rates is left out.
  // The rates have a common measure, so there are few different places between two old samples: their weights are worked out once.
  uint32_t common = rate, rest = kRate;
  while (rest) {
    const uint32_t r = common % rest;
    common = rest, rest = r;
  }
  const uint32_t phases = kRate / common, step = rate / common;
  const double cut = rate > kRate ? static_cast<double>(kRate) / rate : 1;
  constexpr int32_t kLobes = 16;
  const int32_t reach = static_cast<int32_t>(kLobes / cut) + 1, width = reach * 2;
  Room<float> weights(a, uint64_t{phases} * static_cast<uint32_t>(width));
  if (!weights) [[unlikely]] return no_memory(error);
  for (uint32_t p = 0; p < phases; ++p)
    for (int32_t k = 0; k < width; ++k) {
      const double x = k - reach + 1 - static_cast<double>(p) / phases, edge = x / reach;
      weights.view()[uint64_t{p} * static_cast<uint32_t>(width) + static_cast<uint32_t>(k)] = static_cast<float>(edge > -1 && edge < 1 ? cut * sinc(x * cut) * (0.5 + 0.5 * fmath::cos(kPi * edge)) : 0);
    }
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t place = i * step, whole = place / phases;
    const ArrayView<const float> w = weights.view().subview(place % phases * static_cast<uint32_t>(width), static_cast<uint32_t>(width));
    float sum = 0;
    for (int32_t k = 0; k < width; ++k) {
      const int64_t from = static_cast<int64_t>(whole) + k - reach + 1;
      if (from >= 0 && static_cast<uint64_t>(from) < frames) sum += w[static_cast<uint32_t>(k)] * at(static_cast<uint64_t>(from));
    }
    if (!out->push_back(sum)) [[unlikely]] return no_memory(error);
  }
  return true;
}

// How high a tone sounds (Slaney's scale: straight up to 1000 Hz, then in equal ratios), and back.
double pitch_of(double hertz) { return hertz < 1000 ? hertz * 3 / 200 : 15 + fmath::ln(hertz / 1000) * 27 / fmath::ln(6.4); }
double hertz_of(double pitch) { return pitch < 15 ? pitch * 200 / 3 : 1000 * fmath::exp((pitch - 15) * fmath::ln(6.4) / 27); }

}  // namespace

bool scale_picture(ArrayView<const uint32_t> from, uint32_t width, uint32_t height, ArrayView<uint32_t> to, uint32_t to_width, uint32_t to_height, bool sharp, allocators::IAllocator& allocator) {
  if (width == 0 || height == 0 || from.size() != uint64_t{width} * height || to.size() != uint64_t{to_width} * to_height || to.empty()) [[unlikely]] return false;
  if (width == to_width && height == to_height) return to.copy_from(from);
  const Shares across(allocator, width, to_width, sharp), down(allocator, height, to_height, sharp);
  Room<float> rows(allocator, uint64_t{to_width} * height * 3);      // scaled across, not yet down
  if (!across || !down || !rows) [[unlikely]] return false;
  for (uint32_t y = 0; y < height; ++y) {
    const ArrayView<const uint32_t> line = from.subview(uint64_t{y} * width, width);
    const ArrayView<float> result = rows.view().subview(uint64_t{y} * to_width * 3, uint64_t{to_width} * 3);
    for (uint32_t x = 0; x < to_width; ++x) {
      const ArrayView<const uint32_t> pixels = line.dropped(across.first.view()[x]).at_most(across.width);
      const ArrayView<const float> share = across.share.view().subview(uint64_t{x} * across.width, across.width);
      float r = 0, g = 0, b = 0;
      for (uint64_t k = 0; k < pixels.size(); ++k) {
        const uint32_t p = pixels[k];
        r += share[k] * static_cast<float>(p >> 16 & 255), g += share[k] * static_cast<float>(p >> 8 & 255), b += share[k] * static_cast<float>(p & 255);
      }
      result[x * 3] = r, result[x * 3 + 1] = g, result[x * 3 + 2] = b;
    }
  }
  Room<float> sum(allocator, uint64_t{to_width} * 3);
  if (!sum) [[unlikely]] return false;
  for (uint32_t y = 0; y < to_height; ++y) {
    sum.view().fill(0);
    for (uint32_t k = 0; k < down.width && down.first.view()[y] + k < height; ++k) {
      const float share = down.share.view()[uint64_t{y} * down.width + k];
      const ArrayView<const float> row = rows.view().subview(uint64_t{down.first.view()[y] + k} * to_width * 3, uint64_t{to_width} * 3);
      for (uint64_t i = 0; i < row.size(); ++i) sum.view()[i] += row[i] * share;
    }
    for (uint32_t x = 0; x < to_width; ++x) to[uint64_t{y} * to_width + x] = 0xFF000000u | to_byte(sum.view()[x * 3]) << 16 | to_byte(sum.view()[x * 3 + 1]) << 8 | to_byte(sum.view()[x * 3 + 2]);
  }
  return true;
}

bool sound_bands(ArrayView<const float> samples, uint32_t bands, ArrayView<float> out, allocators::IAllocator& allocator) {
  const uint64_t frames = samples.size() / kHop;
  if (frames == 0 || bands == 0 || out.size() != frames * bands) [[unlikely]] return false;
  // The parts of each tone in each band: triangles between neighbouring bands' middles, wide ones lower.
  Room<float> shares(allocator, uint64_t{bands} * kTones), turns(allocator, kWindow * 2), window(allocator, kWindow), part(allocator, kWindow), step(allocator, kWindow * 2), power(allocator, kTones);
  if (!shares || !turns || !window || !part || !step || !power) [[unlikely]] return false;
  const double top = pitch_of(kRate / 2.0);
  for (uint32_t b = 0; b < bands; ++b) {
    const double low = hertz_of(top * b / (bands + 1)), middle = hertz_of(top * (b + 1) / (bands + 1)), high = hertz_of(top * (b + 2) / (bands + 1));
    for (uint32_t t = 0; t < kTones; ++t) {
      const double hertz = static_cast<double>(t) * kRate / kWindow, up = (hertz - low) / (middle - low), down = (high - hertz) / (high - middle), least = up < down ? up : down;
      shares.view()[uint64_t{b} * kTones + t] = static_cast<float>(least > 0 ? least * 2 / (high - low) : 0);
    }
  }
  for (uint32_t i = 0; i < kWindow; ++i) {
    const double angle = 2 * kPi * i / kWindow;
    turns.view()[i * 2] = static_cast<float>(fmath::cos(angle)), turns.view()[i * 2 + 1] = static_cast<float>(-fmath::sin(angle));
    window.view()[i] = static_cast<float>(0.5 - 0.5 * fmath::cos(angle));
  }
  const ArrayView<const float> turn = turns.view();
  const int64_t last = static_cast<int64_t>(samples.size()) - 1;
  float most = -1e30f;
  for (uint64_t f = 0; f < frames; ++f) {
    for (uint32_t i = 0; i < kWindow; ++i) {      // (around the frame's start; beyond the ends the sound is mirrored)
      int64_t at = static_cast<int64_t>(f * kHop + i) - kWindow / 2;
      at = at < 0 ? -at : at;
      at = at > last ? 2 * last - at : at;
      part.view()[i] = at >= 0 && at <= last ? samples[static_cast<uint64_t>(at)] * window.view()[i] : 0;
    }
    // The Fourier transform of 400 = 16 * 25 numbers: 16 of 25 each (every 16th number), then each tone from those 16.
    constexpr uint32_t kOuter = 16, kInner = kWindow / kOuter;
    for (uint32_t o = 0; o < kOuter; ++o)
      for (uint32_t k = 0; k < kInner; ++k) {
        float re = 0, im = 0;
        for (uint32_t i = 0; i < kInner; ++i) {
          const uint32_t angle = i * k % kInner * kOuter;
          re += part.view()[i * kOuter + o] * turn[angle * 2], im += part.view()[i * kOuter + o] * turn[angle * 2 + 1];
        }
        step.view()[(o * kInner + k) * 2] = re, step.view()[(o * kInner + k) * 2 + 1] = im;
      }
    for (uint32_t t = 0; t < kTones; ++t) {
      float re = 0, im = 0;
      for (uint32_t o = 0; o < kOuter; ++o) {
        const uint32_t angle = o * t % kWindow, from = o * kInner + t % kInner;
        const float a = step.view()[from * 2], b = step.view()[from * 2 + 1], c = turn[angle * 2], s = turn[angle * 2 + 1];
        re += a * c - b * s, im += a * s + b * c;
      }
      power.view()[t] = re * re + im * im;
    }
    for (uint32_t b = 0; b < bands; ++b) {
      const ArrayView<const float> share = shares.view().subview(uint64_t{b} * kTones, kTones);
      float sum = 0;
      for (uint32_t t = 0; t < kTones; ++t) sum += share[t] * power.view()[t];
      const float level = static_cast<float>(fmath::ln(sum > 1e-10f ? static_cast<double>(sum) : 1e-10) / 2.302585092994046);
      out[f * bands + b] = level;
      most = level > most ? level : most;
    }
  }
  for (float& level : out) level = ((level > most - 8 ? level : most - 8) + 4) / 4;
  return true;
}

bool prepare_picture(ConstByteView file, const MediaShape& s, MediaParts* out, String* error) {
  allocators::IAllocator& a = error->allocator();
  media::Image picture(a);
  out->clear();
  if (!s.pictures() || !read_picture(file, &picture, error)) return false;
  const uint32_t width = picture.width(), height = picture.height(), longest = width > height ? width : height;
  Room<uint32_t> square(a, uint64_t{s.side} * s.side);
  UniquePointer<MediaPart> whole = UniquePointer<MediaPart>::make(a, a);
  const bool gemma = s.kind == MediaShape::Kind::Gemma3;
  if (!square || !whole || !scale_picture(picture.frame(0), width, height, square.view(), s.side, s.side, !gemma, a) || !add_square(square.view(), s.side, 0, 0, s, whole.get())) [[unlikely]] return no_memory(error);
  if (gemma) {
    if (!whole->before.assign("\n\n<start_of_image>") || !whole->after.assign("<end_of_image>\n\n") || !out->push_back(util::move(whole))) [[unlikely]] return no_memory(error);
    return true;
  }
  // Idefics 3 sees a large picture in squares, up to four by four, and then as a whole.
  const uint32_t squares = (longest + s.side - 1) / s.side, across = squares < 4 ? squares : 4;
  const uint32_t columns = static_cast<uint32_t>((uint64_t{width} * across + longest - 1) / longest), rows = static_cast<uint32_t>((uint64_t{height} * across + longest - 1) / longest);
  const bool parts = columns * rows > 1;
  if (parts) {
    const uint32_t all_width = columns * s.side, all_height = rows * s.side;
    Room<uint32_t> large(a, uint64_t{all_width} * all_height);
    if (!large || !scale_picture(picture.frame(0), width, height, large.view(), all_width, all_height, true, a)) [[unlikely]] return no_memory(error);
    for (uint32_t r = 0; r < rows; ++r)
      for (uint32_t c = 0; c < columns; ++c) {
        UniquePointer<MediaPart> part = UniquePointer<MediaPart>::make(a, a);
        if (!part || !part->before.assign("<fake_token_around_image><row_") || !part->before.append_uint(r + 1) || !part->before.append("_col_") || !part->before.append_uint(c + 1) || !part->before.push_back('>') ||
            (c + 1 == columns && !part->after.assign("\n")) || !add_square(large.view(), all_width, c * s.side, r * s.side, s, part.get()) || !out->push_back(util::move(part))) [[unlikely]]
          return no_memory(error);
      }
  }
  if (!whole->before.assign(parts ? "\n<fake_token_around_image><global-img>" : "<fake_token_around_image><global-img>") || !whole->after.assign("<fake_token_around_image>") || !out->push_back(util::move(whole))) [[unlikely]]
    return no_memory(error);
  return true;
}

bool prepare_sound(ConstByteView file, const MediaShape& s, MediaParts* out, String* error) {
  allocators::IAllocator& a = error->allocator();
  List<float> samples(a);
  out->clear();
  if (!s.sounds() || !read_sound(file, &samples, error)) return false;
  constexpr uint32_t kLeast = kRate / 5;
  while (samples.count() % kHop || samples.count() < kLeast)      // (silence up to a whole frame)
    if (!samples.push_back(0)) [[unlikely]] return no_memory(error);
  const uint64_t piece = uint64_t{s.most_frames()} * kHop;
  for (uint64_t at = 0; at < samples.count(); at += piece) {
    const ArrayView<const float> some = samples.view().dropped(at).at_most(piece);
    if (some.size() < kLeast && out->count()) break;      // (nothing can be said in so short a time)
    UniquePointer<MediaPart> part = UniquePointer<MediaPart>::make(a, a);
    if (!part) [[unlikely]] return no_memory(error);
    part->frames = static_cast<uint32_t>(some.size() / kHop), part->tokens = s.tokens(part->frames);
    if (!part->data.append_unwritten(uint64_t{part->frames} * s.bands * 4) || !sound_bands(some, s.bands, part->data.writable_view().cast<float>(), a) || !out->push_back(util::move(part))) [[unlikely]]
      return no_memory(error);
  }
  return true;
}

}  // namespace ai
