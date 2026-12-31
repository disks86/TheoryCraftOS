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

// ALAC decoder and encoder. Decoder follows the published ALAC bitstream: adaptive Golomb
// residuals, the adaptive FIR predictor, the lossless stereo matrix, and shifted-off low bytes.
// Encoder writes the standard uncompressed (escape) element, which is valid for every decoder.
#include "Media/Audio/Alac.hpp"

namespace media {

namespace {

constexpr uint32_t kMaxFrameLength = 4096;

uint32_t be16(ConstByteView v, uint64_t at) {
  return (uint32_t{v[at]} << 8) | v[at + 1];
}
uint32_t be32(ConstByteView v, uint64_t at) {
  return (be16(v, at) << 16) | be16(v, at + 2);
}

bool valid_config(const AlacConfig& c) {
  if (c.frame_length == 0 || c.frame_length > kMaxFrameLength) return false;
  if (c.compatible_version != 0) return false;
  if (c.bit_depth < 8 || c.bit_depth > 32) return false;
  if (c.kb < 1 || c.kb > 23) return false;
  if (c.channels < 1 || c.channels > 8) return false;
  if (c.sample_rate == 0) return false;
  return true;
}

uint32_t clz32(uint32_t x) { return x ? static_cast<uint32_t>(__builtin_clz(x)) : 32u; }
uint32_t floor_log2(uint32_t x) { return 31u - clz32(x); }

// MSB-first bit reader over a packet. Every read checks that enough bits remain; once a read
// fails the reader stays failed and returns zero.
struct BitReader {
  ConstByteView data;
  uint64_t bitpos = 0;
  bool bad = false;

  BitReader() = default;
  explicit BitReader(ConstByteView d) : data(d) {}

  bool available(uint64_t n) const {
    if (bad || data.size() > UINT64_MAX / 8) return false;
    const uint64_t total = data.size() * 8;
    return bitpos <= total && n <= total - bitpos;
  }

  bool read(uint32_t n, uint32_t* out) {
    if (out) *out = 0;
    if (n > 32 || !available(n)) {
      bad = true;
      return false;
    }
    uint64_t pos = bitpos;
    uint32_t value = 0;
    uint32_t left = n;
    while (left > 0) {
      const uint64_t byte = pos >> 3;
      const uint32_t off = static_cast<uint32_t>(pos & 7);
      uint32_t take = 8 - off;
      if (take > left) take = left;
      const uint32_t mask = (uint32_t{1} << take) - 1u;
      const uint32_t bits = (static_cast<uint32_t>(data[byte]) >> (8 - off - take)) & mask;
      value = (value << take) | bits;
      pos += take;
      left -= take;
    }
    bitpos = pos;
    if (out) *out = value;
    return true;
  }

  bool peek(uint32_t n, uint32_t* out) {
    BitReader copy = *this;
    if (!copy.read(n, out)) {
      bad = true;
      return false;
    }
    return true;
  }

  bool skip(uint64_t n) {
    if (!available(n)) {
      bad = true;
      return false;
    }
    bitpos += n;
    return true;
  }

  bool align_byte() {
    const uint32_t rem = static_cast<uint32_t>(bitpos & 7);
    return rem == 0 || skip(8 - rem);
  }

  int32_t read_signed(uint32_t n) {
    uint32_t v = 0;
    if (n == 0 || n > 32 || !read(n, &v)) {
      bad = true;
      return 0;
    }
    if (n < 32 && (v & (uint32_t{1} << (n - 1)))) v |= ~((uint32_t{1} << n) - 1u);
    return static_cast<int32_t>(v);
  }
};

// Reads one adaptive-Golomb code: 9 one bits are an escape to a raw `escape_bits` field;
// otherwise the unary prefix and the low `k`-bit part give prefix * m + extra.
bool decode_scalar(BitReader& r, uint32_t k, uint32_t m, uint32_t escape_bits, uint32_t* out) {
  uint32_t prefix = 0;
  while (prefix < 9) {
    uint32_t bit = 0;
    if (!r.read(1, &bit)) return false;
    if (bit == 0) break;
    ++prefix;
  }
  if (prefix == 9) return r.read(escape_bits, out);
  if (k == 1) {
    *out = prefix;
    return true;
  }
  uint32_t v = 0;
  if (!r.peek(k, &v)) return false;
  uint64_t result = uint64_t{prefix} * m;
  if (v >= 2) {
    if (!r.skip(k)) return false;
    result += v - 1;
  } else {
    if (!r.skip(k - 1)) return false;
  }
  *out = static_cast<uint32_t>(result);
  return true;
}

int32_t zigzag_to_signed(uint32_t n) {
  const int64_t magnitude = int64_t{n >> 1} + int64_t{n & 1u};
  if (n & 1u) return static_cast<int32_t>(-magnitude);
  return static_cast<int32_t>(n >> 1);
}

// Adaptive Golomb decode of `count` residuals into `out`.
bool decode_rice(BitReader& r, int32_t* out, uint32_t count, uint32_t bits, uint32_t pb, const AlacConfig& cfg) {
  uint32_t mb = cfg.mb;
  bool zmode = false;
  const uint32_t wb = (uint32_t{1} << cfg.kb) - 1u;
  uint32_t c = 0;
  while (c < count) {
    const uint32_t mean = mb >> 9;
    uint32_t k = floor_log2(mean + 3u);
    if (k > cfg.kb) k = cfg.kb;
    const uint32_t m = (uint32_t{1} << k) - 1u;
    uint32_t n = 0;
    if (!decode_scalar(r, k, m, bits, &n)) return false;
    const uint32_t zmode_add = zmode ? 1u : 0u;
    const uint32_t ndecode = n + zmode_add;
    out[c++] = zigzag_to_signed(ndecode);
    mb = pb * (n + zmode_add) + mb - ((pb * mb) >> 9);
    if (n > 0xFFFFu) mb = 0xFFFFu;
    zmode = false;
    if (mb < 128u && c < count) {
      zmode = true;
      const int k_run = static_cast<int>(clz32(mb)) - 24 + static_cast<int>((mb + 16u) >> 6);
      if (k_run < 1 || k_run > 31) return false;
      const uint32_t kr = static_cast<uint32_t>(k_run);
      const uint32_t mz = ((uint32_t{1} << kr) - 1u) & wb;
      uint32_t run = 0;
      if (!decode_scalar(r, kr, mz, 16, &run)) return false;
      if (run > count - c) return false;
      for (uint32_t j = 0; j < run; ++j) out[c++] = 0;
      if (run >= 65535u) zmode = false;
      mb = 0;
    }
  }
  return true;
}

int32_t sign_of_int64(int64_t v) { return v > 0 ? 1 : (v < 0 ? -1 : 0); }

// Keeps the low `bits` bits and sign-extends, matching ALAC's arithmetic shifts to the channel width.
int32_t wrap_bits(int64_t v, uint32_t bits) {
  if (bits >= 32) return static_cast<int32_t>(static_cast<uint32_t>(v));
  const uint32_t mask = (uint32_t{1} << bits) - 1u;
  uint32_t u = static_cast<uint32_t>(v) & mask;
  if (u & (uint32_t{1} << (bits - 1))) u |= ~mask;
  return static_cast<int32_t>(u);
}

void first_order(int32_t* x, uint32_t num, uint32_t bits) {
  if (num == 0) return;
  int32_t prev = x[0];
  for (uint32_t j = 1; j < num; ++j) {
    prev = wrap_bits(int64_t{x[j]} + prev, bits);
    x[j] = prev;
  }
}

// Adaptive FIR prediction over residuals in place. The coefficients are updated sample by sample.
void adaptive_decode(int32_t* x, uint32_t num, int16_t* coefs, uint32_t numactive, uint32_t bits, uint32_t denshift) {
  if (num == 0) return;
  if (numactive == 0) return;
  if (numactive == 31) {
    first_order(x, num, bits);
    return;
  }
  uint32_t first = numactive;
  if (first > num - 1) first = num - 1;
  for (uint32_t j = 1; j <= first; ++j) x[j] = wrap_bits(int64_t{x[j]} + x[j - 1], bits);
  if (num <= numactive + 1) return;
  const uint32_t lim = numactive + 1;
  const int64_t denhalf = denshift ? (int64_t{1} << (denshift - 1)) : 0;
  for (uint32_t j = lim; j < num; ++j) {
    const int32_t top = x[j - lim];
    int64_t sum = 0;
    for (uint32_t k = 0; k < numactive; ++k) sum += int64_t{coefs[k]} * (int64_t{x[j - 1 - k]} - top);
    const int32_t residual = x[j];
    int64_t budget = residual;
    const int32_t sg = residual > 0 ? 1 : (residual < 0 ? -1 : 0);
    const int64_t predicted = int64_t{residual} + top + ((sum + denhalf) >> denshift);
    x[j] = wrap_bits(predicted, bits);
    if (sg > 0) {
      for (int k = static_cast<int>(numactive) - 1; k >= 0; --k) {
        const int64_t dd = int64_t{top} - x[j - 1 - static_cast<uint32_t>(k)];
        const int32_t sgn = sign_of_int64(dd);
        coefs[k] = static_cast<int16_t>(static_cast<int32_t>(coefs[k]) - sgn);
        budget -= int64_t{numactive - static_cast<uint32_t>(k)} * ((int64_t{sgn} * dd) >> denshift);
        if (budget <= 0) break;
      }
    } else if (sg < 0) {
      for (int k = static_cast<int>(numactive) - 1; k >= 0; --k) {
        const int64_t dd = int64_t{top} - x[j - 1 - static_cast<uint32_t>(k)];
        const int32_t sgn = sign_of_int64(dd);
        coefs[k] = static_cast<int16_t>(static_cast<int32_t>(coefs[k]) + sgn);
        budget -= int64_t{numactive - static_cast<uint32_t>(k)} * ((int64_t{-sgn} * dd) >> denshift);
        if (budget >= 0) break;
      }
    }
  }
}

int16_t to_s16(int64_t value, uint32_t bit_depth, uint32_t bytes_shifted, uint32_t low) {
  int64_t v = value;
  if (bytes_shifted != 0) v = v * (int64_t{1} << (bytes_shifted * 8)) + int64_t{low};
  if (bit_depth > 16) v >>= (bit_depth - 16);
  else if (bit_depth < 16) v *= (int64_t{1} << (16 - bit_depth));
  if (v > 32767) return 32767;
  if (v < -32768) return -32768;
  return static_cast<int16_t>(v);
}

// Decodes one SCE/LFE or CPE payload after its 3-bit element tag has been read.
bool decode_element(BitReader& r, const AlacConfig& cfg, bool stereo, uint32_t channel_index, uint32_t output_channels,
                    int16_t* out, uint32_t max_frames, uint32_t* out_frames) {
  uint32_t instance = 0, unused = 0, flags = 0;
  if (!r.read(4, &instance) || !r.read(12, &unused) || unused != 0 || !r.read(4, &flags)) return false;
  const bool partial = (flags >> 3) != 0;
  const uint32_t bytes_shifted = (flags >> 1) & 3u;
  const bool escape = (flags & 1u) != 0;
  if (bytes_shifted == 3) return false;

  uint32_t frames = cfg.frame_length;
  if (partial) {
    uint32_t hi = 0, lo = 0;
    if (!r.read(16, &hi) || !r.read(16, &lo)) return false;
    frames = (hi << 16) | lo;
  }
  if (frames == 0 || frames > cfg.frame_length || frames > max_frames) return false;
  const uint32_t elem_channels = stereo ? 2u : 1u;

  int32_t buf[2 * kMaxFrameLength];
  int32_t* u = buf;
  int32_t* v = buf + kMaxFrameLength;

  if (escape) {
    const uint32_t read_bits = stereo ? cfg.bit_depth : (cfg.bit_depth - bytes_shifted * 8);
    if (read_bits < 1 || read_bits > 32) return false;
    for (uint32_t i = 0; i < frames; ++i) {
      u[i] = r.read_signed(read_bits);
      if (stereo) v[i] = r.read_signed(read_bits);
      if (r.bad) return false;
    }
    for (uint32_t i = 0; i < frames; ++i) {
      const uint64_t at = uint64_t{i} * output_channels + channel_index;
      out[at] = to_s16(u[i], cfg.bit_depth, 0, 0);
      if (stereo) out[at + 1] = to_s16(v[i], cfg.bit_depth, 0, 0);
    }
    *out_frames = frames;
    return true;
  }

  uint32_t chan_bits = cfg.bit_depth - bytes_shifted * 8 + (stereo ? 1u : 0u);
  if (chan_bits < 1 || chan_bits > 32) return false;

  uint32_t mix_bits = 0, mix_res_u = 0;
  if (!r.read(8, &mix_bits) || !r.read(8, &mix_res_u)) return false;
  const int32_t mix_res = static_cast<int8_t>(mix_res_u);
  if (stereo && mix_bits >= 32) return false;

  int16_t coefs_u[32] = {};
  int16_t coefs_v[32] = {};
  uint32_t mode_u = 0, den_u = 0, pbf_u = 0, num_u = 0;
  uint32_t mode_v = 0, den_v = 0, pbf_v = 0, num_v = 0;
  uint32_t header = 0;
  if (!r.read(8, &header)) return false;
  mode_u = header >> 4;
  den_u = header & 15u;
  if (!r.read(8, &header)) return false;
  pbf_u = (header >> 5) & 7u;
  num_u = header & 31u;
  for (uint32_t i = 0; i < num_u; ++i) {
    uint32_t c = 0;
    if (!r.read(16, &c)) return false;
    coefs_u[i] = static_cast<int16_t>(c);
  }
  if (stereo) {
    if (!r.read(8, &header)) return false;
    mode_v = header >> 4;
    den_v = header & 15u;
    if (!r.read(8, &header)) return false;
    pbf_v = (header >> 5) & 7u;
    num_v = header & 31u;
    for (uint32_t i = 0; i < num_v; ++i) {
      uint32_t c = 0;
      if (!r.read(16, &c)) return false;
      coefs_v[i] = static_cast<int16_t>(c);
    }
  }

  BitReader shift_reader;
  const bool have_shift = bytes_shifted != 0;
  if (have_shift) {
    shift_reader = r;
    if (!r.skip(uint64_t{bytes_shifted * 8} * frames * elem_channels)) return false;
  }

  const uint32_t pb_u = (uint32_t{cfg.pb} * pbf_u) / 4u;
  const uint32_t pb_v = (uint32_t{cfg.pb} * pbf_v) / 4u;
  if (!decode_rice(r, u, frames, chan_bits, pb_u, cfg)) return false;
  if (stereo && !decode_rice(r, v, frames, chan_bits, pb_v, cfg)) return false;

  if (mode_u != 0) first_order(u, frames, chan_bits);
  adaptive_decode(u, frames, coefs_u, num_u, chan_bits, den_u);
  if (stereo) {
    if (mode_v != 0) first_order(v, frames, chan_bits);
    adaptive_decode(v, frames, coefs_v, num_v, chan_bits, den_v);
  }

  const uint32_t low_bits = bytes_shifted * 8;
  for (uint32_t i = 0; i < frames; ++i) {
    uint32_t low_u = 0, low_v = 0;
    if (have_shift) {
      if (!shift_reader.read(low_bits, &low_u)) return false;
      if (stereo && !shift_reader.read(low_bits, &low_v)) return false;
    }
    const uint64_t at = uint64_t{i} * output_channels + channel_index;
    if (stereo) {
      int64_t l = u[i], rr = v[i];
      if (mix_res != 0) {
        l = int64_t{u[i]} + v[i] - ((int64_t{mix_res} * int64_t{v[i]}) >> mix_bits);
        rr = l - v[i];
      }
      out[at] = to_s16(l, cfg.bit_depth, bytes_shifted, low_u);
      out[at + 1] = to_s16(rr, cfg.bit_depth, bytes_shifted, low_v);
    } else {
      out[at] = to_s16(u[i], cfg.bit_depth, bytes_shifted, low_u);
    }
  }
  *out_frames = frames;
  return true;
}

class BitWriter {
 public:
  explicit BitWriter(ByteBuffer* out) : out_(out) {}

  void put(uint32_t value, uint32_t n) {
    for (int i = static_cast<int>(n) - 1; i >= 0 && ok_; --i) {
      acc_ = static_cast<uint8_t>((acc_ << 1) | ((value >> i) & 1u));
      if (++fill_ == 8) {
        ok_ = out_->put8(acc_);
        acc_ = 0;
        fill_ = 0;
      }
    }
  }

  void align() {
    if (fill_ != 0) put(0, 8 - fill_);
  }

  bool ok() const { return ok_; }

 private:
  ByteBuffer* out_;
  uint8_t acc_ = 0;
  uint8_t fill_ = 0;
  bool ok_ = true;
};

}  // namespace

bool parse_alac_config(ConstByteView cookie, AlacConfig* out) {
  if (!out || cookie.size() < 24) return false;
  AlacConfig c;
  c.frame_length = be32(cookie, 0);
  c.compatible_version = cookie[4];
  c.bit_depth = cookie[5];
  c.pb = cookie[6];
  c.mb = cookie[7];
  c.kb = cookie[8];
  c.channels = cookie[9];
  c.max_run = static_cast<uint16_t>(be16(cookie, 10));
  c.max_frame_bytes = be32(cookie, 12);
  c.avg_bitrate = be32(cookie, 16);
  c.sample_rate = be32(cookie, 20);
  if (!valid_config(c)) return false;
  *out = c;
  return true;
}

bool make_alac_config(const AlacConfig& config, ByteBuffer* out) {
  if (!out || !valid_config(config)) return false;
  uint8_t b[24];
  b[0] = static_cast<uint8_t>(config.frame_length >> 24);
  b[1] = static_cast<uint8_t>(config.frame_length >> 16);
  b[2] = static_cast<uint8_t>(config.frame_length >> 8);
  b[3] = static_cast<uint8_t>(config.frame_length);
  b[4] = config.compatible_version;
  b[5] = config.bit_depth;
  b[6] = config.pb;
  b[7] = config.mb;
  b[8] = config.kb;
  b[9] = config.channels;
  b[10] = static_cast<uint8_t>(config.max_run >> 8);
  b[11] = static_cast<uint8_t>(config.max_run);
  b[12] = static_cast<uint8_t>(config.max_frame_bytes >> 24);
  b[13] = static_cast<uint8_t>(config.max_frame_bytes >> 16);
  b[14] = static_cast<uint8_t>(config.max_frame_bytes >> 8);
  b[15] = static_cast<uint8_t>(config.max_frame_bytes);
  b[16] = static_cast<uint8_t>(config.avg_bitrate >> 24);
  b[17] = static_cast<uint8_t>(config.avg_bitrate >> 16);
  b[18] = static_cast<uint8_t>(config.avg_bitrate >> 8);
  b[19] = static_cast<uint8_t>(config.avg_bitrate);
  b[20] = static_cast<uint8_t>(config.sample_rate >> 24);
  b[21] = static_cast<uint8_t>(config.sample_rate >> 16);
  b[22] = static_cast<uint8_t>(config.sample_rate >> 8);
  b[23] = static_cast<uint8_t>(config.sample_rate);
  return out->append(ConstByteView(b, 24));
}

uint32_t decode_alac_frame(const AlacConfig& config, ConstByteView packet, int16_t* out, uint32_t max_frames) {
  if (!out || !valid_config(config) || max_frames == 0) return 0;
  BitReader r(packet);
  uint32_t channel_index = 0;
  uint32_t frames = 0;
  bool have_frames = false;
  uint32_t elements = 0;
  while (channel_index < config.channels) {
    if (++elements > 32) return 0;
    uint32_t tag = 0;
    if (!r.read(3, &tag)) return 0;
    if (tag == 0 || tag == 3) {  // SCE or LFE
      if (channel_index + 1 > config.channels) return 0;
      uint32_t element_frames = 0;
      if (!decode_element(r, config, false, channel_index, config.channels, out, max_frames, &element_frames)) return 0;
      if (have_frames && element_frames != frames) return 0;
      frames = element_frames;
      have_frames = true;
      channel_index += 1;
    } else if (tag == 1) {  // CPE
      if (channel_index + 2 > config.channels) return 0;
      uint32_t element_frames = 0;
      if (!decode_element(r, config, true, channel_index, config.channels, out, max_frames, &element_frames)) return 0;
      if (have_frames && element_frames != frames) return 0;
      frames = element_frames;
      have_frames = true;
      channel_index += 2;
    } else if (tag == 4) {  // DSE, skipped
      uint32_t tmp = 0, align = 0, count = 0;
      if (!r.read(4, &tmp) || !r.read(1, &align) || !r.read(8, &count)) return 0;
      if (count == 255) {
        uint32_t ext = 0;
        if (!r.read(8, &ext)) return 0;
        count += ext;
      }
      if (align && !r.align_byte()) return 0;
      if (!r.skip(uint64_t{count} * 8)) return 0;
    } else if (tag == 6) {  // FIL, skipped
      uint32_t count = 0;
      if (!r.read(4, &count)) return 0;
      if (count == 15) {
        uint32_t ext = 0;
        if (!r.read(8, &ext)) return 0;
        count = 15 + ext - 1;
      }
      if (!r.skip(uint64_t{count} * 8)) return 0;
    } else if (tag == 7) {  // END before every channel was decoded
      return 0;
    } else {
      return 0;  // CCE and PCE are not supported, matching the reference decoder
    }
  }
  return have_frames ? frames : 0;
}

bool encode_alac_frame(const AlacConfig& config, ConstByteView interleaved_pcm, uint32_t frames, ByteBuffer* out) {
  if (!out || !valid_config(config) || config.bit_depth != 16 || (config.channels != 1 && config.channels != 2)) return false;
  if (frames == 0 || frames > config.frame_length) return false;
  const uint64_t needed = uint64_t{frames} * config.channels * 2;
  if (interleaved_pcm.size() < needed) return false;
  const uint64_t start = out->size();
  BitWriter w(out);
  const bool stereo = config.channels == 2;
  const bool partial = frames != config.frame_length;
  w.put(stereo ? 1u : 0u, 3);  // CPE or SCE
  w.put(0, 4);                 // element instance tag
  w.put(0, 12);                // unused header bits
  w.put((partial ? 8u : 0u) | 1u, 4);  // partial flag, bytes shifted 0, escape flag 1
  if (partial) w.put(frames, 32);
  for (uint32_t i = 0; i < frames && w.ok(); ++i) {
    for (uint32_t c = 0; c < config.channels; ++c) {
      const uint64_t at = (uint64_t{i} * config.channels + c) * 2;
      const uint16_t sample = static_cast<uint16_t>(interleaved_pcm[at]) | (static_cast<uint16_t>(interleaved_pcm[at + 1]) << 8);
      w.put(sample, 16);
    }
  }
  w.put(7u, 3);  // END element
  w.align();
  if (!w.ok()) {
    out->truncate(start);
    return false;
  }
  return true;
}

}  // namespace media
