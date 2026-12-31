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

#include "Media/Audio/Tta.hpp"

namespace media {

namespace {

constexpr uint64_t kNoOffset = ~uint64_t{0};

uint16_t le16(ConstByteView d, uint64_t at) { return static_cast<uint16_t>(d[at] | (uint32_t{d[at + 1]} << 8)); }
uint32_t le32(ConstByteView d, uint64_t at) {
  return uint32_t{d[at]} | (uint32_t{d[at + 1]} << 8) | (uint32_t{d[at + 2]} << 16) | (uint32_t{d[at + 3]} << 24);
}

bool tag_is(ConstByteView d, uint64_t at, const char* tag) {
  for (uint32_t i = 0; i < 4; ++i)
    if (d[at + i] != static_cast<uint8_t>(tag[i])) return false;
  return true;
}

uint32_t crc32(ConstByteView data) {
  struct Table {
    uint32_t v[256];
    Table() {
      for (uint32_t i = 0; i < 256; ++i) {
        uint32_t r = i;
        for (int k = 0; k < 8; ++k) r = (r & 1) ? (r >> 1) ^ 0xEDB88320u : r >> 1;
        v[i] = r;
      }
    }
  };
  static const Table table;
  uint32_t crc = 0xFFFFFFFFu;
  for (uint8_t byte : data) crc = table.v[(crc ^ byte) & 0xFF] ^ (crc >> 8);
  return crc ^ 0xFFFFFFFFu;
}

// A TTA1 file can have an ID3v2 tag in front of its header.
uint64_t tta_offset(ConstByteView d) {
  if (d.size() >= 10 && d[0] == 'I' && d[1] == 'D' && d[2] == '3' && d[3] < 0xFF && d[4] < 0xFF &&
      (d[6] & 0x80) == 0 && (d[7] & 0x80) == 0 && (d[8] & 0x80) == 0 && (d[9] & 0x80) == 0) {
    const uint32_t size = (uint32_t{d[6]} << 21) | (uint32_t{d[7]} << 14) | (uint32_t{d[8]} << 7) | d[9];
    const uint64_t total = 10 + uint64_t{size} + ((d[5] & 0x10) ? 10 : 0);
    if (total <= d.size()) return total;
  }
  if (d.size() >= 4 && tag_is(d, 0, "TTA1")) return 0;
  return kNoOffset;
}

bool valid_bits(uint32_t bits) { return bits == 8 || bits == 16 || bits == 24 || bits == 32; }

struct Header {
  uint32_t format = 0, channels = 0, bits = 0, rate = 0, samples = 0;
  uint64_t start = 0;
};

bool parse_header(ConstByteView data, Header* h) {
  const uint64_t at = tta_offset(data);
  if (at == kNoOffset || at + 22 > data.size()) return false;
  if (!tag_is(data, at, "TTA1")) return false;
  h->start = at;
  h->format = le16(data, at + 4);
  h->channels = le16(data, at + 6);
  h->bits = le16(data, at + 8);
  h->rate = le32(data, at + 10);
  h->samples = le32(data, at + 14);
  if (h->format != 1 || h->channels < 1 || h->channels > 2 || !valid_bits(h->bits)) return false;
  if (h->rate < audio::StreamFormat::kMinRate || h->rate > audio::StreamFormat::kMaxRate) return false;
  if (h->samples == 0) return false;
  if (crc32(data.subview(at, 18)) != le32(data, at + 18)) return false;
  return true;
}

uint32_t frame_length(uint32_t rate) { return static_cast<uint32_t>(uint64_t{256} * rate / 245); }

// The shifts used by the two-parameter Rice code. Above bit 31 the reference tables saturate.
uint32_t shift_one(uint32_t k) {
  if (k <= 31) return uint32_t{1} << k;
  if (k <= 39) return 0x80000000u;
  return 0xFFFFFFFFu;
}
uint32_t shift_sixteen(uint32_t k) { return shift_one(k + 4); }

void tune_rice(uint32_t* k, uint32_t sum) {
  if (*k > 0 && sum < shift_sixteen(*k))
    --*k;
  else if (sum > shift_sixteen(*k + 1))
    ++*k;
}

int32_t add32(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)); }
int32_t sub32(int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b)); }

int32_t predict(int32_t previous, uint32_t k) {
  if (k == 0) return 0;
  return static_cast<int32_t>((int64_t{previous} * ((int64_t{1} << k) - 1)) >> k);
}

uint32_t filter_shift(uint32_t bytes_per_sample) {
  static constexpr uint32_t kShift[4] = {10, 9, 10, 12};
  return kShift[bytes_per_sample - 1];
}

int32_t clamp16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

// The adaptive 8-tap filter shared by the decoder and encoder. All arithmetic wraps modulo 2^32, as the format does.
struct Filter {
  int32_t qm[8] = {};
  int32_t dx[8] = {};
  int32_t dl[8] = {};
  int32_t error = 0;
  int32_t shift = 9;
  int32_t round = 256;

  void init(uint32_t bytes_per_sample) {
    for (int i = 0; i < 8; ++i) qm[i] = dx[i] = dl[i] = 0;
    error = 0;
    shift = static_cast<int32_t>(filter_shift(bytes_per_sample));
    round = static_cast<int32_t>(shift_one(static_cast<uint32_t>(shift - 1)));
  }
};

// Reads bits from the least significant end of each byte, as TTA streams pack them.
struct BitReader {
  ConstByteView data;
  uint64_t bit_position = 0;
  bool ok = true;

  uint64_t left() const { return data.size() * 8 - bit_position; }

  uint32_t bit() {
    if (bit_position >= data.size() * 8) {
      ok = false;
      return 0;
    }
    const uint32_t v = (data[bit_position / 8] >> (bit_position % 8)) & 1;
    ++bit_position;
    return v;
  }

  bool read(uint32_t n, uint64_t* out) {
    if (n == 0) {
      *out = 0;
      return true;
    }
    if (n > 64 || n > left()) {
      ok = false;
      return false;
    }
    uint64_t v = 0;
    uint32_t got = 0;
    while (got < n) {
      const uint64_t pos = bit_position;
      const uint32_t take = (8 - static_cast<uint32_t>(pos % 8)) < (n - got) ? (8 - static_cast<uint32_t>(pos % 8)) : (n - got);
      const uint32_t mask = (uint32_t{1} << take) - 1;
      v |= uint64_t{(data[pos / 8] >> (pos % 8)) & mask} << got;
      bit_position += take;
      got += take;
    }
    *out = v;
    return true;
  }

  uint32_t unary() {
    uint32_t count = 0;
    while (ok && bit() != 0) {
      if (++count > (uint32_t{1} << 24)) {
        ok = false;
        break;
      }
    }
    return count;
  }
};

struct BitWriter {
  ByteBuffer* out;
  uint64_t bits = 0;
  uint32_t count = 0;
  bool ok = true;

  explicit BitWriter(ByteBuffer* buffer) : out(buffer) {}

  void write(uint64_t value, uint32_t n) {
    if (!ok || n == 0) return;
    if (n > 64) {
      ok = false;
      return;
    }
    const uint64_t mask = n == 64 ? ~uint64_t{0} : ((uint64_t{1} << n) - 1);
    bits |= (value & mask) << count;
    count += n;
    while (count >= 8) {
      ok = out->put8(static_cast<uint8_t>(bits & 0xFF)) && ok;
      bits >>= 8;
      count -= 8;
    }
  }

  void write_ones(uint32_t n) {
    while (ok && n > 0) {
      const uint32_t take = n > 32 ? 32 : n;
      write(take == 32 ? 0xFFFFFFFFu : ((uint32_t{1} << take) - 1), take);
      n -= take;
    }
  }

  void flush() {
    if (!ok) return;
    if (count != 0) ok = out->put8(static_cast<uint8_t>(bits & 0xFF)) && ok;
    bits = 0;
    count = 0;
  }
};

struct Rice {
  uint32_t k0 = 10, k1 = 10, sum0 = 0, sum1 = 0;

  void init() {
    k0 = k1 = 10;
    sum0 = sum1 = shift_sixteen(10);
  }

  bool decode(BitReader& r, int32_t* out) {
    uint32_t unary = r.unary();
    if (!r.ok) return false;
    uint32_t depth = 0;
    uint32_t k = k0;
    if (unary != 0) {
      depth = 1;
      k = k1;
      --unary;
    }
    if (k > 40) return false;
    if (k < 32 && unary > (0xFFFFFFFFu >> k)) return false;
    if (k >= 32 && unary != 0) return false;
    uint64_t low = 0;
    if (!r.read(k, &low)) return false;
    uint64_t wide = (uint64_t{unary} << k) | low;
    if (wide > 0xFFFFFFFFull) return false;
    uint32_t value = static_cast<uint32_t>(wide);
    if (depth == 1) {
      sum1 += value - (sum1 >> 4);
      tune_rice(&k1, sum1);
      const uint64_t total = uint64_t{value} + shift_one(k0);
      if (total > 0xFFFFFFFFull) return false;
      value = static_cast<uint32_t>(total);
    }
    sum0 += value - (sum0 >> 4);
    tune_rice(&k0, sum0);
    *out = static_cast<int32_t>(1u + ((value >> 1) ^ ((value & 1u) - 1u)));
    return true;
  }

  void encode(BitWriter& w, int32_t sample) {
    const uint32_t value = sample > 0 ? (static_cast<uint32_t>(sample) << 1) - 1u
                                      : static_cast<uint32_t>(-int64_t{sample}) << 1;
    uint32_t k = k0;
    sum0 += value - (sum0 >> 4);
    tune_rice(&k0, sum0);
    uint32_t unary = 0;
    uint32_t rest = value;
    if (value >= shift_one(k)) {
      rest = value - shift_one(k);
      k = k1;
      sum1 += rest - (sum1 >> 4);
      tune_rice(&k1, sum1);
      unary = 1 + (k >= 32 ? 0 : (rest >> k));
    }
    if (unary > (uint32_t{1} << 24)) {
      w.ok = false;
      return;
    }
    w.write_ones(unary);
    w.write(0, 1);
    if (k != 0) w.write(rest, k);
  }
};

struct Channel {
  Filter filter;
  Rice rice;
  int32_t predictor = 0;
};

void init_channels(Channel* channels, uint32_t count, uint32_t bytes_per_sample) {
  for (uint32_t c = 0; c < count; ++c) {
    channels[c].filter.init(bytes_per_sample);
    channels[c].rice.init();
    channels[c].predictor = 0;
  }
}

int32_t prediction_shift(uint32_t bytes_per_sample) {
  switch (bytes_per_sample) {
    case 1: return 4;
    case 2:
    case 3: return 5;
    default: return 0;
  }
}

bool decode_frame(ConstByteView frame, uint32_t channels, uint32_t bits, uint32_t frame_samples, int16_t* out) {
  if (frame.size() < 5) return false;
  const ConstByteView payload = frame.subview(0, frame.size() - 4);
  if (crc32(payload) != le32(frame, frame.size() - 4)) return false;
  const uint32_t bytes_per_sample = (bits + 7) / 8;
  Channel state[2];
  init_channels(state, channels, bytes_per_sample);
  BitReader r{payload, 0, true};
  const int32_t pred_shift = prediction_shift(bytes_per_sample);
  for (uint32_t i = 0; i < frame_samples; ++i) {
    int32_t value[2] = {};
    for (uint32_t c = 0; c < channels; ++c) {
      int32_t symbol = 0;
      if (!state[c].rice.decode(r, &symbol)) return false;
      int32_t filtered = symbol;
      Filter& fl = state[c].filter;
      // Undo the adaptive filter: coefficients follow the sign of the previous residual.
      if (fl.error < 0)
        for (int j = 0; j < 8; ++j) fl.qm[j] = sub32(fl.qm[j], fl.dx[j]);
      else if (fl.error > 0)
        for (int j = 0; j < 8; ++j) fl.qm[j] = add32(fl.qm[j], fl.dx[j]);
      uint32_t round = static_cast<uint32_t>(fl.round);
      for (int j = 0; j < 8; ++j) round += static_cast<uint32_t>(fl.dl[j]) * static_cast<uint32_t>(fl.qm[j]);
      for (int j = 0; j < 4; ++j) {
        fl.dx[j] = fl.dx[j + 1];
        fl.dl[j] = fl.dl[j + 1];
      }
      fl.dx[4] = (fl.dl[4] >> 30) | 1;
      fl.dx[5] = ((fl.dl[5] >> 30) | 2) & ~1;
      fl.dx[6] = ((fl.dl[6] >> 30) | 2) & ~1;
      fl.dx[7] = ((fl.dl[7] >> 30) | 4) & ~3;
      fl.error = filtered;
      filtered = add32(filtered, static_cast<int32_t>(round) >> fl.shift);
      fl.dl[4] = sub32(0, fl.dl[5]);
      fl.dl[5] = sub32(0, fl.dl[6]);
      fl.dl[6] = sub32(filtered, fl.dl[7]);
      fl.dl[7] = filtered;
      fl.dl[5] = add32(fl.dl[5], fl.dl[6]);
      fl.dl[4] = add32(fl.dl[4], fl.dl[5]);

      int32_t reconstructed = filtered;
      if (pred_shift != 0) reconstructed = add32(reconstructed, predict(state[c].predictor, static_cast<uint32_t>(pred_shift)));
      state[c].predictor = reconstructed;
      value[c] = reconstructed;
    }
    if (channels == 2) {
      value[1] = add32(value[1], value[0] / 2);
      value[0] = sub32(value[1], value[0]);
    }
    for (uint32_t c = 0; c < channels; ++c) {
      int32_t sample = value[c];
      switch (bytes_per_sample) {
        case 1: sample = clamp16(sample << 8); break;
        case 2: sample = clamp16(sample); break;
        case 3: sample >>= 8; sample = clamp16(sample); break;
        default: sample >>= 16; sample = clamp16(sample); break;
      }
      out[uint64_t{i} * channels + c] = static_cast<int16_t>(sample);
    }
  }
  return r.ok;
}

bool append_le32(ByteBuffer* out, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    if (!out->put8(static_cast<uint8_t>(v >> (8 * i)))) return false;
  return true;
}

}  // namespace

bool looks_like_tta(ConstByteView data) {
  const uint64_t at = tta_offset(data);
  if (at == kNoOffset || at + 22 > data.size()) return false;
  if (!tag_is(data, at, "TTA1")) return false;
  const uint32_t format = le16(data, at + 4);
  const uint32_t channels = le16(data, at + 6);
  const uint32_t bits = le16(data, at + 8);
  const uint32_t rate = le32(data, at + 10);
  const uint32_t samples = le32(data, at + 14);
  if (format != 1 || channels < 1 || channels > 2 || !valid_bits(bits)) return false;
  if (rate < audio::StreamFormat::kMinRate || rate > audio::StreamFormat::kMaxRate) return false;
  return samples != 0;
}

bool decode_tta(ConstByteView data, AudioData* out) {
  if (!out) return false;
  out->clear();
  Header h;
  if (!parse_header(data, &h)) return false;
  const uint64_t flen = frame_length(h.rate);
  if (flen == 0) return false;
  const uint64_t last = h.samples % flen == 0 ? flen : h.samples % flen;
  const uint64_t frame_count = h.samples / flen + (last < flen ? 1 : 0);
  if (frame_count == 0) return false;
  const uint64_t table_bytes = frame_count * 4;
  const uint64_t table_at = h.start + 22;
  if (table_bytes > data.size() - table_at) return false;
  const uint64_t table_crc_at = table_at + table_bytes;
  if (table_crc_at + 4 > data.size()) return false;
  if (crc32(data.subview(table_at, table_bytes)) != le32(data, table_crc_at)) return false;
  uint64_t frame_at = table_crc_at + 4;

  // Every frame size has to fit in the file, and in 32 bits.
  uint64_t check_at = frame_at;
  for (uint64_t i = 0; i < frame_count; ++i) {
    const uint32_t size = le32(data, table_at + i * 4);
    if (size < 4 || size > data.size() - check_at) return false;
    check_at += size;
  }

  audio::StreamFormat format;
  format.sample_rate = h.rate;
  format.channels = static_cast<uint8_t>(h.channels);
  format.type = audio::SampleType::S16;
  if (!format.valid() || !out->create(format, h.samples)) return false;
  ArrayView<int16_t> samples = out->samples();
  for (uint64_t i = 0; i < frame_count; ++i) {
    const uint32_t size = le32(data, table_at + i * 4);
    const uint64_t remaining = h.samples - i * flen;
    const uint32_t count = static_cast<uint32_t>(remaining < flen ? remaining : flen);
    if (!decode_frame(data.subview(frame_at, size), h.channels, h.bits, count, samples.data() + i * flen * h.channels)) {
      out->clear();
      return false;
    }
    frame_at += size;
  }
  // Anything after the last frame is a tag (APEv2, ID3v1) and is not part of the sound.
  return true;
}

bool encode_tta(const AudioData& audio, ByteBuffer* out) {
  if (!out) return false;
  const audio::StreamFormat& f = audio.format();
  if (audio.empty() || !f.valid() || audio.frame_count() > 0xFFFFFFFFull) return false;
  const uint32_t channels = f.channels, rate = f.sample_rate;
  const uint64_t total = audio.frame_count();
  const uint64_t flen = frame_length(rate);
  if (flen == 0) return false;
  const uint64_t frame_count = total / flen + (total % flen != 0 ? 1 : 0);
  if (frame_count == 0 || frame_count > 0xFFFFFFFFull) return false;

  ByteBuffer frames(audio.allocator());
  ByteBuffer table(audio.allocator());
  bool ok = true;
  for (uint64_t index = 0; index < frame_count && ok; ++index) {
    const uint64_t remaining = total - index * flen;
    const uint32_t count = static_cast<uint32_t>(remaining < flen ? remaining : flen);
    Channel state[2];
    init_channels(state, channels, 2);
    ByteBuffer frame(audio.allocator());
    BitWriter w(&frame);
    for (uint32_t i = 0; i < count; ++i) {
      const int16_t* source = audio.samples().data() + (index * flen + i) * channels;
      int32_t value[2];
      if (channels == 2) {
        const int32_t left = source[0], right = source[1];
        const int32_t res = right - left;
        value[0] = res;
        value[1] = right - res / 2;
      } else {
        value[0] = source[0];
      }
      for (uint32_t c = 0; c < channels; ++c) {
        int32_t input = value[c];
        const int32_t previous = input;
        const uint32_t pshift = prediction_shift(2);
        input = sub32(input, predict(state[c].predictor, pshift));
        state[c].predictor = previous;

        // The encoder's adaptive filter is the exact inverse of the decoder's.
        Filter& fl = state[c].filter;
        if (fl.error < 0)
          for (int j = 0; j < 8; ++j) fl.qm[j] = sub32(fl.qm[j], fl.dx[j]);
        else if (fl.error > 0)
          for (int j = 0; j < 8; ++j) fl.qm[j] = add32(fl.qm[j], fl.dx[j]);
        uint32_t round = static_cast<uint32_t>(fl.round);
        for (int j = 0; j < 8; ++j) round += static_cast<uint32_t>(fl.dl[j]) * static_cast<uint32_t>(fl.qm[j]);
        for (int j = 0; j < 4; ++j) {
          fl.dx[j] = fl.dx[j + 1];
          fl.dl[j] = fl.dl[j + 1];
        }
        fl.dx[4] = (fl.dl[4] >> 30) | 1;
        fl.dx[5] = ((fl.dl[5] >> 30) | 2) & ~1;
        fl.dx[6] = ((fl.dl[6] >> 30) | 2) & ~1;
        fl.dx[7] = ((fl.dl[7] >> 30) | 4) & ~3;
        fl.dl[4] = sub32(0, fl.dl[5]);
        fl.dl[5] = sub32(0, fl.dl[6]);
        fl.dl[6] = sub32(input, fl.dl[7]);
        fl.dl[7] = input;
        fl.dl[5] = add32(fl.dl[5], fl.dl[6]);
        fl.dl[4] = add32(fl.dl[4], fl.dl[5]);
        const int32_t residual = sub32(input, static_cast<int32_t>(round) >> fl.shift);
        fl.error = residual;
        state[c].rice.encode(w, residual);
      }
    }
    w.flush();
    if (!w.ok) {
      ok = false;
      break;
    }
    const uint32_t crc = crc32(frame.view());
    ok = append_le32(&frame, crc);
    const uint64_t size = frame.size();
    if (!ok || size > 0xFFFFFFFFull) {
      ok = false;
      break;
    }
    ok = append_le32(&table, static_cast<uint32_t>(size)) && frames.append(frame.view());
  }
  if (!ok) return false;

  // Stream header (22 bytes): signature, format, channels, bits, rate, samples and CRC.
  uint8_t header[22];
  for (int i = 0; i < 22; ++i) header[i] = 0;
  header[0] = 'T';
  header[1] = 'T';
  header[2] = 'A';
  header[3] = '1';
  header[4] = 1;
  header[6] = static_cast<uint8_t>(channels);
  header[8] = 16;
  for (int i = 0; i < 4; ++i) {
    header[10 + i] = static_cast<uint8_t>(rate >> (8 * i));
    header[14 + i] = static_cast<uint8_t>(static_cast<uint32_t>(total) >> (8 * i));
  }
  const uint32_t header_crc = crc32(ConstByteView(header, 18));
  for (int i = 0; i < 4; ++i) header[18 + i] = static_cast<uint8_t>(header_crc >> (8 * i));
  const uint32_t table_crc = crc32(table.view());
  return out->append(ConstByteView(header, 22)) && out->append(table.view()) && append_le32(out, table_crc) &&
         out->append(frames.view());
}

}  // namespace media
