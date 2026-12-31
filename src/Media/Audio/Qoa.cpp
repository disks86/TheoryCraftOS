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

#include "Media/Audio/Qoa.hpp"

namespace media {

namespace {

constexpr uint32_t kSliceLen = 20;
constexpr uint32_t kSlicesPerFrame = 256;
constexpr uint32_t kFrameLen = kSliceLen * kSlicesPerFrame;
constexpr uint32_t kLmsLen = 4;
constexpr uint32_t kMaxChannels = 8;
constexpr uint32_t kMaxSampleRate = 0xFFFFFF;

// Quantised 3-bit residuals index this table for residuals in the range -8 .. 8. Zero maps to the same code as the
// smallest positive residual; the encoder always rounds away from zero, so a zero residual is the only value that uses it.
constexpr uint32_t kQuantTab[17] = {7, 7, 7, 5, 5, 3, 3, 1, 0, 0, 2, 2, 4, 4, 6, 6, 6};

// ((1 << 16) + scalefactor - 1) / scalefactor, for the fixed-point division in the encoder. The scalefactors themselves are
// round(pow(s + 1, 2.75)); the encoder uses their reciprocals and the decoder uses the dequantisation table below.
constexpr int32_t kReciprocalTab[16] = {65536, 9363, 3121, 1457, 781, 475, 311, 216, 156, 117, 90, 71, 57, 47, 39, 32};

// round(scalefactor * {0.75, -0.75, 2.5, -2.5, 4.5, -4.5, 7, -7}), rounding ties away from zero.
constexpr int32_t kDequantTab[16][8] = {
    {1, -1, 3, -3, 5, -5, 7, -7},
    {5, -5, 18, -18, 32, -32, 49, -49},
    {16, -16, 53, -53, 95, -95, 147, -147},
    {34, -34, 113, -113, 203, -203, 315, -315},
    {63, -63, 210, -210, 378, -378, 588, -588},
    {104, -104, 345, -345, 621, -621, 966, -966},
    {158, -158, 528, -528, 950, -950, 1477, -1477},
    {228, -228, 760, -760, 1368, -1368, 2128, -2128},
    {316, -316, 1053, -1053, 1895, -1895, 2947, -2947},
    {422, -422, 1405, -1405, 2529, -2529, 3934, -3934},
    {548, -548, 1828, -1828, 3290, -3290, 5117, -5117},
    {696, -696, 2320, -2320, 4176, -4176, 6496, -6496},
    {868, -868, 2893, -2893, 5207, -5207, 8099, -8099},
    {1064, -1064, 3548, -3548, 6386, -6386, 9933, -9933},
    {1286, -1286, 4288, -4288, 7718, -7718, 12005, -12005},
    {1536, -1536, 5120, -5120, 9216, -9216, 14336, -14336},
};

struct Lms {
  int32_t history[kLmsLen] = {};
  int32_t weights[kLmsLen] = {};
};

uint16_t be16(ConstByteView d, uint64_t at) {
  return static_cast<uint16_t>((uint16_t{d[at]} << 8) | d[at + 1]);
}

uint32_t be24(ConstByteView d, uint64_t at) {
  return (uint32_t{d[at]} << 16) | (uint32_t{d[at + 1]} << 8) | d[at + 2];
}

uint32_t be32(ConstByteView d, uint64_t at) {
  return (uint32_t{d[at]} << 24) | (uint32_t{d[at + 1]} << 16) | (uint32_t{d[at + 2]} << 8) | d[at + 3];
}

uint64_t be64(ConstByteView d, uint64_t at) {
  return (uint64_t{be32(d, at)} << 32) | be32(d, at + 4);
}

int16_t be_s16(ConstByteView d, uint64_t at) { return static_cast<int16_t>(be16(d, at)); }

bool put_be16(ByteBuffer* out, uint32_t v) {
  const uint8_t b[2] = {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
  return out->append(ConstByteView(b, 2));
}

bool put_be24(ByteBuffer* out, uint32_t v) {
  const uint8_t b[3] = {static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
  return out->append(ConstByteView(b, 3));
}

bool put_be32(ByteBuffer* out, uint32_t v) {
  const uint8_t b[4] = {static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
  return out->append(ConstByteView(b, 4));
}

bool put_be64(ByteBuffer* out, uint64_t v) {
  return put_be32(out, static_cast<uint32_t>(v >> 32)) && put_be32(out, static_cast<uint32_t>(v));
}

int64_t lms_predict(const Lms& lms) {
  int64_t sum = 0;
  for (uint32_t i = 0; i < kLmsLen; ++i) sum += int64_t{lms.weights[i]} * int64_t{lms.history[i]};
  return sum >> 13;
}

void lms_update(Lms* lms, int32_t sample, int32_t residual) {
  const int32_t delta = residual >> 4;
  for (uint32_t i = 0; i < kLmsLen; ++i) lms->weights[i] += lms->history[i] < 0 ? -delta : delta;
  for (uint32_t i = 0; i + 1 < kLmsLen; ++i) lms->history[i] = lms->history[i + 1];
  lms->history[kLmsLen - 1] = sample;
}

int32_t clamp16(int64_t v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : static_cast<int32_t>(v); }

// Rounds the scaled residual to an integer away from zero without turning small values into zero.
int32_t qoa_div(int32_t v, uint32_t scalefactor) {
  const int64_t reciprocal = kReciprocalTab[scalefactor];
  const int64_t n = (int64_t{v} * reciprocal + (int64_t{1} << 15)) >> 16;
  const int64_t sign_v = (v > 0) - (v < 0);
  const int64_t sign_n = (n > 0) - (n < 0);
  return static_cast<int32_t>(n + sign_v - sign_n);
}

// The encoder's penalty keeps the LMS weights from growing without bound on difficult signals.
uint64_t weights_penalty(const Lms& lms) {
  int64_t sum = 0;
  for (uint32_t i = 0; i < kLmsLen; ++i) sum += int64_t{lms.weights[i]} * int64_t{lms.weights[i]};
  int64_t penalty = (sum >> 18) - 0x8ff;
  if (penalty < 0) penalty = 0;
  return static_cast<uint64_t>(penalty);
}

}  // namespace

bool looks_like_qoa(ConstByteView data) {
  return data.size() >= 4 && data[0] == 'q' && data[1] == 'o' && data[2] == 'a' && data[3] == 'f';
}

bool decode_qoa(ConstByteView data, AudioData* out) {
  if (!out) return false;
  out->clear();
  if (data.size() < 16 || !looks_like_qoa(data)) return false;
  const uint32_t total = be32(data, 4);
  if (total == 0 || total > (uint32_t{1} << 31)) return false;

  allocators::IAllocator& allocator = out->allocator();
  ByteBuffer pcm(allocator);
  uint64_t at = 8;
  uint32_t decoded = 0, qoa_channels = 0, rate = 0, out_channels = 0;

  while (decoded < total) {
    if (at + 8 > data.size()) [[unlikely]] return false;
    const uint32_t channels = data[at];
    const uint32_t frame_rate = be24(data, at + 1);
    const uint32_t fsamples = be16(data, at + 4);
    const uint32_t fsize = be16(data, at + 6);
    if (channels < 1 || channels > kMaxChannels || frame_rate < 1 || frame_rate > kMaxSampleRate || fsamples == 0 || fsamples > kFrameLen) [[unlikely]]
      return false;
    const uint32_t slices = (fsamples + kSliceLen - 1) / kSliceLen;
    if (slices > kSlicesPerFrame) [[unlikely]] return false;
    const uint64_t header_size = 8 + uint64_t{channels} * 16;
    const uint64_t expected_size = header_size + uint64_t{slices} * channels * 8;
    if (fsize != expected_size || at + expected_size > data.size()) [[unlikely]] return false;
    if (fsamples > total - decoded) [[unlikely]] return false;

    if (decoded == 0) {
      qoa_channels = channels;
      rate = frame_rate;
      out_channels = channels > 1 ? 2 : 1;
    } else if (channels != qoa_channels || frame_rate != rate) [[unlikely]] {
      return false;
    }

    uint64_t p = at + 8;
    Lms lms[2];
    for (uint32_t c = 0; c < channels; ++c) {
      if (c < out_channels) {
        for (uint32_t i = 0; i < kLmsLen; ++i) lms[c].history[i] = be_s16(data, p + i * 2);
        for (uint32_t i = 0; i < kLmsLen; ++i) lms[c].weights[i] = be_s16(data, p + 8 + i * 2);
      }
      p += 16;
    }

    int32_t slice_samples[2][kSliceLen];
    for (uint32_t sample_index = 0; sample_index < fsamples; sample_index += kSliceLen) {
      const uint32_t count = fsamples - sample_index < kSliceLen ? fsamples - sample_index : kSliceLen;
      for (uint32_t c = 0; c < channels; ++c) {
        const uint64_t word = be64(data, p);
        p += 8;
        if (c >= out_channels) continue;
        const uint32_t scalefactor = static_cast<uint32_t>(word >> 60);
        uint64_t slice = word << 4;
        for (uint32_t i = 0; i < count; ++i) {
          const int64_t predicted = lms_predict(lms[c]);
          const uint32_t quantized = static_cast<uint32_t>(slice >> 61);
          const int32_t dequantized = kDequantTab[scalefactor][quantized];
          const int32_t reconstructed = clamp16(predicted + dequantized);
          slice_samples[c][i] = reconstructed;
          slice <<= 3;
          lms_update(&lms[c], reconstructed, dequantized);
        }
      }
      for (uint32_t i = 0; i < count; ++i)
        for (uint32_t c = 0; c < out_channels; ++c)
          if (!pcm.put16(static_cast<uint16_t>(static_cast<int16_t>(slice_samples[c][i])))) [[unlikely]] return false;
    }
    if (p != at + expected_size) [[unlikely]] return false;
    decoded += fsamples;
    at += expected_size;
  }

  audio::StreamFormat format;
  format.sample_rate = rate;
  format.channels = static_cast<uint8_t>(out_channels);
  format.type = audio::SampleType::S16;
  if (!out->create(format, total)) [[unlikely]] return false;
  const uint64_t bytes = uint64_t{total} * out_channels * 2;
  if (pcm.size() != bytes) [[unlikely]] return false;
  __builtin_memcpy(out->samples().data(), pcm.view().data(), bytes);
  return true;
}

bool encode_qoa(const AudioData& audio, ByteBuffer* out) {
  if (!out) return false;
  out->clear();
  if (audio.empty()) return false;
  const uint32_t channels = audio.format().channels;
  const uint32_t rate = audio.format().sample_rate;
  const uint64_t frames = audio.frame_count();
  if ((channels != 1 && channels != 2) || rate == 0 || rate > kMaxSampleRate || frames == 0 || frames > 0xFFFFFFFFull) [[unlikely]] return false;

  if (!out->put_tag("qoaf") || !put_be32(out, static_cast<uint32_t>(frames))) [[unlikely]] return false;

  Lms lms[2];
  for (uint32_t c = 0; c < channels; ++c) {
    lms[c].weights[0] = 0;
    lms[c].weights[1] = 0;
    lms[c].weights[2] = -(1 << 13);
    lms[c].weights[3] = 1 << 14;
  }

  bool ok = true;
  for (uint64_t start = 0; start < frames && ok; start += kFrameLen) {
    const uint32_t frame_len = static_cast<uint32_t>(frames - start < kFrameLen ? frames - start : kFrameLen);
    const uint32_t slices = (frame_len + kSliceLen - 1) / kSliceLen;
    const uint32_t frame_size = 8 + channels * 16 + slices * channels * 8;
    if (frame_size > 0xFFFF || !out->put8(static_cast<uint8_t>(channels)) || !put_be24(out, rate) || !put_be16(out, frame_len) ||
        !put_be16(out, frame_size)) [[unlikely]] {
      ok = false;
      break;
    }
    for (uint32_t c = 0; c < channels; ++c) {
      for (uint32_t i = 0; i < kLmsLen; ++i) ok = ok && put_be16(out, static_cast<uint16_t>(lms[c].history[i]));
      for (uint32_t i = 0; i < kLmsLen; ++i) ok = ok && put_be16(out, static_cast<uint16_t>(lms[c].weights[i]));
    }
    uint32_t previous_scalefactor[2] = {0, 0};
    for (uint32_t sample_index = 0; sample_index < frame_len && ok; sample_index += kSliceLen) {
      const uint32_t slice_len = frame_len - sample_index < kSliceLen ? frame_len - sample_index : kSliceLen;
      for (uint32_t c = 0; c < channels && ok; ++c) {
        uint64_t best_rank = ~uint64_t{0};
        uint64_t best_slice = 0;
        Lms best_lms = lms[c];
        uint32_t best_scalefactor = 0;
        for (uint32_t sfi = 0; sfi < 16; ++sfi) {
          const uint32_t scalefactor = (sfi + previous_scalefactor[c]) & 15;
          Lms trial = lms[c];
          uint64_t slice = scalefactor;
          uint64_t rank = 0;
          bool stopped = false;
          for (uint32_t i = 0; i < slice_len; ++i) {
            const int32_t sample = audio.samples()[(start + sample_index + i) * channels + c];
            const int32_t predicted = static_cast<int32_t>(lms_predict(trial));
            const int32_t residual = sample - predicted;
            const int32_t scaled = qoa_div(residual, scalefactor);
            const int32_t clamped = scaled < -8 ? -8 : scaled > 8 ? 8 : scaled;
            const uint32_t quantized = kQuantTab[static_cast<uint32_t>(clamped + 8)];
            const int32_t dequantized = kDequantTab[scalefactor][quantized];
            const int32_t reconstructed = clamp16(int64_t{predicted} + dequantized);
            const uint64_t penalty = weights_penalty(trial);
            const int64_t error = sample - reconstructed;
            const uint64_t error_sq = static_cast<uint64_t>(error * error);
            rank += error_sq + penalty * penalty;
            if (rank > best_rank) {
              stopped = true;
              break;
            }
            lms_update(&trial, reconstructed, dequantized);
            slice = (slice << 3) | quantized;
          }
          if (!stopped && rank < best_rank) {
            best_rank = rank;
            best_slice = slice;
            best_lms = trial;
            best_scalefactor = scalefactor;
          }
        }
        previous_scalefactor[c] = best_scalefactor;
        lms[c] = best_lms;
        best_slice <<= (kSliceLen - slice_len) * 3;
        ok = ok && put_be64(out, best_slice);
      }
    }
  }
  if (!ok) {
    out->clear();
    return false;
  }
  return true;
}

}  // namespace media
