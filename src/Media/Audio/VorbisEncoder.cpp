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

// Ogg Vorbis I encoder: fixed 256-sample blocks with one mode, floor 1 with two constant posts, residue type 0 and one scalar
// codebook of 4096 uniformly spaced entries. Each 128-sample hop is transformed with a forward MDCT and quantized independently;
// there is no psychoacoustic model, channel coupling or variable block size. The stream is a standard Ogg Vorbis I file that the
// decoder in Vorbis.cpp (and other Vorbis decoders) read.
#include "Math/FloatMath.hpp"
#include "Media/AudioCodecs.hpp"
#include "Media/OggWriter.hpp"
#include "Utility/AllocatedView.hpp"

namespace media {

namespace {

constexpr uint32_t kBlock = 256;
constexpr uint32_t kHalf = kBlock / 2;
constexpr uint32_t kEmit = kBlock / 2;   // (the decoder emits previous_n/4 + n/4 = 128 samples per packet)
constexpr uint32_t kEntries = 4096;
constexpr uint32_t kEntryBits = 12;
constexpr float kMinValue = -4.0f;
constexpr float kStep = 1.0f / 512.0f;

uint32_t ilog(uint32_t v) {
  uint32_t n = 0;
  while (v) {
    ++n;
    v >>= 1;
  }
  return n;
}

class BitWriter {
 public:
  explicit BitWriter(ByteBuffer* out) : out_(out) {}
  void bit(uint32_t v) {
    if ((count_ & 7) == 0) {
      acc_ = 0;
    }
    if (v & 1) acc_ = static_cast<uint8_t>(acc_ | (1u << (count_ & 7)));
    if ((++count_ & 7) == 0) ok_ = out_->put8(acc_) && ok_;
  }
  // A Vorbis integer field: its least significant bit comes first in the stream.
  void write(uint32_t v, int n) {
    for (int i = 0; i < n; ++i) bit((v >> i) & 1u);
  }
  // A Vorbis Huffman codeword: its most significant bit comes first in the stream.
  void code(uint32_t v, int n) {
    for (int i = n - 1; i >= 0; --i) bit((v >> i) & 1u);
  }
  void align() {
    while (count_ & 7) bit(0);
  }
  bool ok() const { return ok_; }
  uint64_t bits() const { return count_; }

 private:
  ByteBuffer* out_;
  uint64_t count_ = 0;
  uint8_t acc_ = 0;
  bool ok_ = true;
};

// A float in the Vorbis float32 packing (sign, 10-bit exponent biased by 788, 21-bit mantissa): the inverse of unpack_float32()
// in Vorbis.cpp.
uint32_t pack_float32(float value) {
  bool negative = value < 0;
  if (negative) value = -value;
  int32_t exponent = 0;
  while (value >= 2.0f) {
    value *= 0.5f;
    ++exponent;
  }
  while (value < 1.0f && value > 0) {
    value *= 2.0f;
    --exponent;
  }
  uint32_t mantissa = static_cast<uint32_t>(value * 1048576.0f + 0.5f);
  if (mantissa >= (1u << 21)) {
    mantissa >>= 1;
    ++exponent;
  }
  const int32_t stored = 788 + exponent - 20;
  return (negative ? 0x80000000u : 0u) | (static_cast<uint32_t>(stored) << 21) | (mantissa & 0x1FFFFFu);
}

float window_value(uint32_t i) {
  const double s = fmath::sin(3.14159265358979323846 / 2.0 * (i + 0.5) / (kBlock / 2));
  return static_cast<float>(fmath::sin(3.14159265358979323846 / 2.0 * s * s));
}

bool put_le32(ByteBuffer* b, uint32_t v) {
  return b->put8(static_cast<uint8_t>(v)) && b->put8(static_cast<uint8_t>(v >> 8)) && b->put8(static_cast<uint8_t>(v >> 16)) &&
         b->put8(static_cast<uint8_t>(v >> 24));
}

bool make_identification(ByteBuffer* p, const AudioData& audio) {
  return p->put8(1) && p->append(ConstByteView(reinterpret_cast<const uint8_t*>("vorbis"), 6)) && put_le32(p, 0) &&
         p->put8(audio.format().channels) && put_le32(p, audio.format().sample_rate) && put_le32(p, 0) && put_le32(p, 0) &&
         put_le32(p, 0) && p->put8(0x88) && p->put8(1);   // blocksize 256/256, framing bit
}

bool make_comment(ByteBuffer* p) {
  static const char kVendor[] = "TheoryCraftOS Audio Editor";
  return p->put8(3) && p->append(ConstByteView(reinterpret_cast<const uint8_t*>("vorbis"), 6)) &&
         put_le32(p, static_cast<uint32_t>(sizeof(kVendor) - 1)) &&
         p->append(ConstByteView(reinterpret_cast<const uint8_t*>(kVendor), sizeof(kVendor) - 1)) && put_le32(p, 0) && p->put8(1);
}

void write_codebook0(BitWriter& w) {
  w.write(0x564342, 24);   // "\x42\x43\x56" read little-endian = 0x564342
  w.write(1, 16);          // dimensions
  w.write(1, 24);          // entries
  w.bit(0);                // not ordered
  w.bit(0);                // not sparse
  w.write(0, 5);           // length 1
  w.write(0, 4);           // lookup type 0 (none)
}

void write_codebook1(BitWriter& w) {
  w.write(0x564342, 24);
  w.write(1, 16);          // dimensions
  w.write(kEntries, 24);   // entries
  w.bit(1);                // ordered lengths
  w.write(kEntryBits - 1, 5);
  w.write(kEntries, static_cast<int>(ilog(kEntries)));   // all entries have length kEntryBits
  w.write(1, 4);           // lookup type 1
  w.write(pack_float32(kMinValue), 32);
  w.write(pack_float32(kStep), 32);
  w.write(15, 4);          // value bits - 1 = 15 (16 bits)
  w.bit(0);                // not sequence
  for (uint32_t e = 0; e < kEntries; ++e) w.write(e, 16);
}

bool make_setup(ByteBuffer* p) {
  BitWriter w(p);
  w.write(5, 8);
  for (const char* c = "vorbis"; *c; ++c) w.write(static_cast<uint8_t>(*c), 8);
  w.write(1, 8);   // codebook count - 1: two books
  write_codebook0(w);
  write_codebook1(w);
  w.write(0, 6);   // time config count - 1
  w.write(0, 16);  // time config 0
  w.write(0, 6);   // floor count - 1
  w.write(1, 16);  // floor type 1
  w.write(0, 5);   // partitions
  w.write(0, 2);   // multiplier - 1 (x1)
  w.write(7, 4);   // rangebits: posts at 0 and 128
  w.write(0, 6);   // residue count - 1
  w.write(0, 16);  // residue type 0
  w.write(0, 24);  // begin
  w.write(kHalf, 24);
  w.write(kHalf - 1, 24);   // partition size
  w.write(0, 6);   // classifications - 1
  w.write(0, 8);   // classbook 0
  w.write(1, 3);   // class 0 cascade: pass 0
  w.bit(0);        // high cascade bits absent
  w.write(1, 8);   // pass 0 book 1
  w.write(0, 6);   // mapping count - 1
  w.write(0, 16);  // mapping 0: type 0
  w.bit(0);        // one submap
  w.bit(0);        // no coupling
  w.write(0, 2);   // reserved
  w.write(0, 8);   // submap 0 time config
  w.write(0, 8);   // floor 0
  w.write(0, 8);   // residue 0
  w.write(0, 6);   // mode count - 1
  w.bit(0);        // mode 0: short block (same size here)
  w.write(0, 16);  // window type
  w.write(0, 16);  // transform type
  w.write(0, 8);   // mapping 0
  w.bit(1);        // framing bit
  w.align();
  return w.ok();
}

bool write_page(ByteBuffer* out, uint8_t type, int64_t granule, uint32_t serial, uint32_t sequence, const ByteBuffer& packet) {
  const ConstByteView view = packet.view();
  return ogg::page(out, type, granule, serial, sequence, &view, 1);
}

// The forward MDCT: X[k] = (4/n) * sum_i x[i] * w[i] * cos(2 pi / n * (i + 1/2 + n/4) * (k + 1/2)), which the decoder's unnormalized
// inverse plus windowed overlap-add turns back into x.
int32_t quantize(float value) {
  const float max_value = kMinValue + static_cast<float>(kEntries - 1) * kStep;
  if (value < kMinValue) value = kMinValue;
  if (value > max_value) value = max_value;
  const float scaled = (value - kMinValue) / kStep;
  int32_t index = static_cast<int32_t>(scaled + 0.5f);
  if (index < 0) index = 0;
  if (index >= static_cast<int32_t>(kEntries)) index = static_cast<int32_t>(kEntries) - 1;
  return index;
}

bool encode_packet(ByteBuffer* packet, const int16_t* input, uint64_t frames, uint32_t channels, int32_t packet_index, const float* window,
                   const float* cosine) {
  const uint64_t first = static_cast<int64_t>(packet_index - 1) * static_cast<int64_t>(kEmit);
  int16_t pcm[2][kBlock];
  for (uint32_t c = 0; c < channels; ++c) {
    for (uint32_t i = 0; i < kBlock; ++i) {
      const int64_t at = static_cast<int64_t>(first) + static_cast<int64_t>(i);
      if (at < 0 || static_cast<uint64_t>(at) >= frames) {
        pcm[c][i] = 0;
      } else {
        pcm[c][i] = input[static_cast<uint64_t>(at) * channels + c];
      }
    }
  }
  int32_t quantized[2][kHalf];
  for (uint32_t c = 0; c < channels; ++c) {
    float sample[kBlock];
    for (uint32_t i = 0; i < kBlock; ++i) sample[i] = static_cast<float>(pcm[c][i]) * window[i] * (1.0f / 32768.0f);
    for (uint32_t k = 0; k < kHalf; ++k) {
      const float* row = cosine + static_cast<uint64_t>(k) * kBlock;
      float sum = 0;
      for (uint32_t i = 0; i < kBlock; ++i) sum += sample[i] * row[i];
      quantized[c][k] = quantize(sum * (4.0f / static_cast<float>(kBlock)));
    }
  }
  packet->clear();
  BitWriter w(packet);
  w.bit(0);   // audio packet
  // mode index: mode count is 1, so ilog(0) = 0 bits.
  for (uint32_t c = 0; c < channels; ++c) {
    w.bit(1);   // floor present
    w.write(255, 8);   // post 0: amplitude index 255 (x1.0)
    w.write(255, 8);   // post 1
  }
  for (uint32_t c = 0; c < channels; ++c) w.bit(0);   // residue classbook (entry 0), one per channel
  for (uint32_t c = 0; c < channels; ++c)
    for (uint32_t k = 0; k < kHalf; ++k) w.code(static_cast<uint32_t>(quantized[c][k]), kEntryBits);
  w.align();
  return w.ok();
}

}  // namespace

bool encode_vorbis(const AudioData& audio, ByteBuffer* out) {
  if (!out) return false;
  out->clear();
  const audio::StreamFormat& format = audio.format();
  if (!format.valid() || format.type != audio::SampleType::S16 || audio.frame_count() == 0) return false;
  const uint32_t channels = format.channels;
  if (channels < 1 || channels > 2) return false;
  const uint64_t frames = audio.frame_count();
  const int16_t* samples = audio.samples().data();
  allocators::IAllocator& allocator = audio.allocator();

  ArrayView<float> scratch = allocate_view<float>(allocator, static_cast<uint64_t>(kHalf + 1) * kBlock + kBlock);
  if (scratch.empty()) return false;
  float* window = scratch.data();
  float* cosine = window + kBlock;
  for (uint32_t i = 0; i < kBlock; ++i) window[i] = window_value(i);
  for (uint32_t k = 0; k < kHalf; ++k)
    for (uint32_t i = 0; i < kBlock; ++i)
      cosine[static_cast<uint64_t>(k) * kBlock + i] =
          static_cast<float>(fmath::cos(2.0 * 3.14159265358979323846 / kBlock * (static_cast<double>(i) + 0.5 + kBlock / 4.0) * (static_cast<double>(k) + 0.5)));

  const uint64_t packets = (frames + kEmit - 1) / kEmit + 1;   // first packet primes the overlap; each later one emits kEmit samples
  if (packets > 0x7FFFFFFFull) {
    release_view(allocator, scratch);
    return false;
  }
  constexpr uint32_t kSerial = 0x54435631u;
  ByteBuffer ident(allocator), comment(allocator), setup(allocator), packet(allocator);
  bool ok = make_identification(&ident, audio) && make_comment(&comment) && make_setup(&setup) && write_page(out, ogg::kFirst, 0, kSerial, 0, ident) &&
            write_page(out, 0, 0, kSerial, 1, comment) && write_page(out, 0, 0, kSerial, 2, setup);
  uint32_t sequence = 3;
  for (uint64_t p = 0; ok && p < packets; ++p) {
    if (!encode_packet(&packet, samples, frames, channels, static_cast<int32_t>(p), window, cosine)) {
      ok = false;
      break;
    }
    const uint64_t emitted = p == 0 ? 0 : p * kEmit;
    const int64_t granule = static_cast<int64_t>(emitted < frames ? emitted : frames);
    const uint8_t type = p + 1 == packets ? ogg::kLast : 0;
    if (!write_page(out, type, granule, kSerial, sequence++, packet)) {
      ok = false;
      break;
    }
  }
  release_view(allocator, scratch);
  if (!ok) out->clear();
  return ok;
}

}  // namespace media
