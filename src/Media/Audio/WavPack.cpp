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

#include "Media/Audio/WavPack.hpp"

#include "Utility/AllocatedView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {
namespace {

constexpr uint32_t kHeaderBytes = 32;
constexpr uint32_t kMaxBlockSamples = 131072;

// Header flags (WavPack 4 and 5).
constexpr uint32_t kBytesStored = 0x00000003u;
constexpr uint32_t kMonoFlag = 0x00000004u;
constexpr uint32_t kHybridFlag = 0x00000008u;
constexpr uint32_t kJointStereo = 0x00000010u;
constexpr uint32_t kFloatData = 0x00000080u;
constexpr uint32_t kInt32Data = 0x00000100u;
constexpr uint32_t kInitialBlock = 0x00000800u;
constexpr uint32_t kFinalBlock = 0x00001000u;
constexpr uint32_t kShiftMask = 0x0003E000u;
constexpr uint32_t kShiftLsb = 13;
constexpr uint32_t kSrateMask = 0x07800000u;
constexpr uint32_t kSrateLsb = 23;
constexpr uint32_t kFalseStereo = 0x40000000u;
constexpr uint32_t kDsdFlag = 0x80000000u;

// Metadata sub-block IDs.
constexpr uint32_t kIdDummy = 0x00;
constexpr uint32_t kIdDecorrTerms = 0x02;
constexpr uint32_t kIdDecorrWeights = 0x03;
constexpr uint32_t kIdDecorrSamples = 0x04;
constexpr uint32_t kIdEntropyVars = 0x05;
constexpr uint32_t kIdHybridProfile = 0x06;
constexpr uint32_t kIdShapingWeights = 0x07;
constexpr uint32_t kIdFloatInfo = 0x08;
constexpr uint32_t kIdInt32Info = 0x09;
constexpr uint32_t kIdWvBitstream = 0x0A;
constexpr uint32_t kIdWvcBitstream = 0x0B;
constexpr uint32_t kIdWvxBitstream = 0x0C;
constexpr uint32_t kIdChannelInfo = 0x0D;
constexpr uint32_t kIdDsdBlock = 0x0E;
constexpr uint32_t kIdRiffHeader = 0x21;
constexpr uint32_t kIdRiffTrailer = 0x22;
constexpr uint32_t kIdAltHeader = 0x23;
constexpr uint32_t kIdAltTrailer = 0x24;
constexpr uint32_t kIdConfigBlock = 0x25;
constexpr uint32_t kIdMd5Checksum = 0x26;
constexpr uint32_t kIdSampleRate = 0x27;
constexpr uint32_t kIdAltExtension = 0x28;
constexpr uint32_t kIdAltMd5Checksum = 0x29;
constexpr uint32_t kIdNewConfigBlock = 0x2A;
constexpr uint32_t kIdChannelIdentities = 0x2B;
constexpr uint32_t kIdWvxNewBitstream = 0x2C;
constexpr uint32_t kIdBlockChecksum = 0x2F;
constexpr uint32_t kIdOptional = 0x20;

constexpr uint32_t kSampleRates[15] = {6000,  8000,  9600,  11025, 12000, 16000, 22050, 24000,
                                       32000, 44100, 48000, 64000, 88200, 96000, 192000};

// Expands WavPack's 16-bit logarithmic value for a sample, median or weight (the reference wp_exp2s table).
constexpr uint8_t kExp2Table[256] = {
    0,   1,   1,   2,   3,   3,   4,   5,   6,   6,   7,   8,   8,   9,   10,  11,  11,  12,  13,  14,  14,  15,  16,  16,  17,  18,  19,  19,  20,  21,  22,  22,
    23,  24,  25,  25,  26,  27,  28,  29,  29,  30,  31,  32,  32,  33,  34,  35,  36,  36,  37,  38,  39,  40,  40,  41,  42,  43,  44,  44,  45,  46,  47,  48,
    48,  49,  50,  51,  52,  53,  53,  54,  55,  56,  57,  58,  58,  59,  60,  61,  62,  63,  64,  65,  65,  66,  67,  68,  69,  70,  71,  72,  72,  73,  74,  75,
    76,  77,  78,  79,  80,  81,  81,  82,  83,  84,  85,  86,  87,  88,  89,  90,  91,  92,  93,  94,  94,  95,  96,  97,  98,  99,  100, 101, 102, 103, 104, 105,
    106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 135, 136, 137, 138,
    139, 140, 141, 142, 143, 144, 145, 146, 147, 149, 150, 151, 152, 153, 154, 155, 156, 157, 159, 160, 161, 162, 163, 164, 165, 166, 168, 169, 170, 171, 172, 173,
    175, 176, 177, 178, 179, 180, 182, 183, 184, 185, 186, 188, 189, 190, 191, 192, 194, 195, 196, 197, 198, 200, 201, 202, 203, 205, 206, 207, 208, 210, 211, 212,
    214, 215, 216, 217, 219, 220, 221, 222, 224, 225, 226, 228, 229, 230, 232, 233, 234, 236, 237, 238, 240, 241, 242, 244, 245, 246, 248, 249, 250, 252, 253, 255};

inline uint16_t le16(ConstByteView d, uint64_t at) {
  return static_cast<uint16_t>(uint16_t{d[at]} | (uint16_t{d[at + 1]} << 8));
}

inline uint32_t le32(ConstByteView d, uint64_t at) {
  return uint32_t{d[at]} | (uint32_t{d[at + 1]} << 8) | (uint32_t{d[at + 2]} << 16) | (uint32_t{d[at + 3]} << 24);
}

inline bool tag_is(ConstByteView d, uint64_t at, const char* tag) {
  for (uint32_t i = 0; i < 4; ++i)
    if (d[at + i] != static_cast<uint8_t>(tag[i])) return false;
  return true;
}

inline int32_t wrap32(uint64_t v) { return static_cast<int32_t>(static_cast<uint32_t>(v)); }

inline uint32_t bit_length(uint32_t v) { return v ? 32u - static_cast<uint32_t>(__builtin_clz(v)) : 0; }

inline uint32_t get_med(const uint32_t med[3], uint32_t index) { return (med[index] >> 4) + 1; }

inline void inc_med(uint32_t med[3], uint32_t index, uint32_t div) {
  med[index] += static_cast<uint32_t>((uint64_t{med[index]} + div) / div * 5);
}

inline void dec_med(uint32_t med[3], uint32_t index, uint32_t div) {
  med[index] -= static_cast<uint32_t>((uint64_t{med[index]} + div - 2) / div * 2);
}

inline int32_t wp_exp2s(int32_t log) {
  if (log < 0) return wrap32(~uint32_t(wp_exp2s(-log)) + 1);   // ~(wp_exp2s(-log) - 1)
  uint32_t value = uint32_t{kExp2Table[log & 0xFF]} | 0x100u;
  const int32_t exponent = log >> 8;
  if (exponent <= 9) return static_cast<int32_t>(value >> (9 - exponent));
  return wrap32(uint32_t{value} << ((exponent - 9) & 31));
}

inline int32_t restore_weight(int8_t byte) {
  int32_t result = static_cast<int32_t>(byte) * 8;
  if (result > 0) result += (result + 64) >> 7;
  return result;
}

inline int32_t apply_weight(int32_t weight, int32_t sample) {
  return wrap32((int64_t{weight} * int64_t{sample} + 512) >> 10);
}

inline int32_t update_weight(int32_t weight, int32_t delta, int32_t source, int32_t result, bool clip) {
  if (source == 0 || result == 0) return weight;
  const uint32_t sign = (uint32_t(source) ^ uint32_t(result)) & 0x80000000u;
  const int32_t s = sign ? -1 : 0;
  const uint32_t us = static_cast<uint32_t>(s);
  if (!clip) return wrap32(uint64_t(uint32_t(delta) ^ us) + (uint64_t(uint32_t(weight)) - us));
  int32_t w = wrap32(uint64_t(uint32_t(weight) ^ us) + (uint64_t(uint32_t(delta)) - us));
  if (w > 1024) w = 1024;
  return wrap32(uint64_t(uint32_t(w) ^ us) - us);
}

// Reads WavPack's bitstream: bits are packed least significant first in each byte.
class BitReader {
 public:
  explicit BitReader(ConstByteView data) : data_(data) {}

  bool bit() {
    if (bit_position_ >= uint64_t{data_.size()} * 8) [[unlikely]] {
      failed_ = true;
      bit_position_ = uint64_t{data_.size()} * 8;
      return false;
    }
    const bool value = ((data_[bit_position_ >> 3] >> (bit_position_ & 7)) & 1) != 0;
    ++bit_position_;
    return value;
  }

  bool bit(bool* out) {
    if (bit_position_ >= uint64_t{data_.size()} * 8) [[unlikely]] {
      failed_ = true;
      return false;
    }
    *out = ((data_[bit_position_ >> 3] >> (bit_position_ & 7)) & 1) != 0;
    ++bit_position_;
    return true;
  }

  // Reads n bits (n <= 31), lowest bit first.
  uint32_t bits(uint32_t n) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < n; ++i) {
      bool b = false;
      if (!bit(&b)) [[unlikely]] return 0;
      value |= uint32_t{b} << i;
    }
    return value;
  }

  // The truncated binary code for a number from 0 to maxcode.
  uint32_t read_code(uint32_t maxcode) {
    if (maxcode < 2) return maxcode ? uint32_t{bit()} : 0;
    const uint32_t count = bit_length(maxcode);
    if (count > 31) [[unlikely]] {
      failed_ = true;
      return 0;
    }
    const uint32_t extras = static_cast<uint32_t>((uint64_t{1} << count) - maxcode - 1);
    uint32_t code = bits(count - 1);
    if (code >= extras) code = (code << 1) - extras + uint32_t{bit()};
    return code;
  }

  bool failed() const { return failed_; }

 private:
  ConstByteView data_;
  uint64_t bit_position_ = 0;
  bool failed_ = false;
};

// The runtime-coded run length (zeros or the escape above LIMIT_ONES).
bool read_run_length(BitReader& reader, uint32_t* length) {
  uint32_t cbits = 0;
  while (cbits < 33) {
    bool b = false;
    if (!reader.bit(&b)) [[unlikely]] return false;
    if (!b) break;
    ++cbits;
  }
  if (cbits >= 33 || reader.failed()) [[unlikely]] return false;
  if (cbits < 2) {
    *length = cbits;
    return true;
  }
  uint32_t mask = 1, value = 0;
  for (uint32_t i = 1; i < cbits; ++i) {
    bool b = false;
    if (!reader.bit(&b)) [[unlikely]] return false;
    if (b) value |= mask;
    mask <<= 1;
  }
  *length = value | mask;
  return !reader.failed();
}

struct DecorrPass {
  int32_t term = 0, delta = 0;
  int32_t weight_a = 0, weight_b = 0;
  int32_t samples_a[8] = {};
  int32_t samples_b[8] = {};
};

struct Block {
  uint32_t flags = 0, block_samples = 0, crc = 0;
  uint32_t blocks = 0;
  uint32_t block_index = 0;
  uint16_t version = 0;
  uint32_t sample_rate = 0;
  uint32_t sample_rate_field = 0;
  uint32_t channels = 0;          // the sound's channels (1 or 2)
  uint32_t out_channels = 0;
  uint32_t bytes_per_sample = 0;
  bool mono_data = false;
  bool joint_stereo = false;
  bool int32_data = false;
  bool has_sample_rate = false;

  DecorrPass passes[16];
  uint32_t term_count = 0;

  uint32_t median[2][3] = {};
  ConstByteView wv_bits;
  ConstByteView wvx_bits;
  uint32_t median_bytes = 0;

  bool has_wvx = false, wvx_new = false;
  uint32_t wvx_crc = 0, wvx_max_width = 0;

  uint8_t int32_sent_bits = 0, int32_zeros = 0, int32_ones = 0, int32_dups = 0;
};

bool parse_metadata(ConstByteView block, Block* out) {
  uint64_t at = kHeaderBytes;
  while (at < block.size()) {
    if (at + 2 > block.size()) [[unlikely]] return false;
    const uint32_t id_byte = block[at];
    uint32_t words = block[at + 1];
    at += 2;
    if (id_byte & 0x80) {
      if (at + 2 > block.size()) [[unlikely]] return false;
      words |= uint32_t{block[at]} << 8;
      words |= uint32_t{block[at + 1]} << 16;
      at += 2;
    }
    const uint64_t padded = uint64_t{words} * 2;
    if (padded == 0 && (id_byte & 0x40)) [[unlikely]] return false;
    const uint64_t length = padded - ((id_byte & 0x40) ? 1 : 0);
    if (at + length + (length & 1) > block.size() || at + padded > block.size()) [[unlikely]] return false;
    const ConstByteView payload = block.subview(at, length);
    at += padded;
    const uint32_t id = id_byte & 0x3F;

    switch (id) {
      case kIdDummy:
      case kIdHybridProfile:
      case kIdShapingWeights:
      case kIdFloatInfo:
      case kIdWvcBitstream:
      case kIdDsdBlock:
      case kIdRiffHeader:
      case kIdRiffTrailer:
      case kIdAltHeader:
      case kIdAltTrailer:
      case kIdConfigBlock:
      case kIdMd5Checksum:
      case kIdAltExtension:
      case kIdAltMd5Checksum:
      case kIdNewConfigBlock:
      case kIdChannelIdentities:
      case kIdBlockChecksum:
        break;

      case kIdDecorrTerms: {
        if (payload.size() > 16) [[unlikely]] return false;
        out->term_count = static_cast<uint32_t>(payload.size());
        for (uint32_t i = 0; i < out->term_count; ++i) {
          DecorrPass pass;
          pass.term = static_cast<int32_t>(payload[i] & 0x1F) - 5;
          pass.delta = static_cast<int32_t>((payload[i] >> 5) & 7);
          const int32_t term = pass.term;
          if (term == 0 || term < -3 || (term > 8 && term < 17) || term > 18 || (out->mono_data && term < 0)) [[unlikely]] return false;
          out->passes[out->term_count - 1 - i] = pass;
        }
        break;
      }

      case kIdDecorrWeights: {
        uint32_t count = out->mono_data ? static_cast<uint32_t>(payload.size()) : static_cast<uint32_t>(payload.size() / 2);
        if (count > out->term_count) [[unlikely]] return false;
        for (uint32_t i = 0; i < out->term_count; ++i) out->passes[i].weight_a = out->passes[i].weight_b = 0;
        uint64_t p = 0;
        for (uint32_t i = 0; i < count; ++i) {
          DecorrPass& pass = out->passes[out->term_count - 1 - i];
          pass.weight_a = restore_weight(static_cast<int8_t>(payload[p++]));
          if (!out->mono_data && p < payload.size()) pass.weight_b = restore_weight(static_cast<int8_t>(payload[p++]));
        }
        break;
      }

      case kIdDecorrSamples: {
        for (uint32_t i = 0; i < out->term_count; ++i)
          for (uint32_t k = 0; k < 8; ++k) out->passes[i].samples_a[k] = out->passes[i].samples_b[k] = 0;
        uint64_t p = 0;
        for (uint32_t i = out->term_count; i > 0 && p < payload.size();) {
          DecorrPass& pass = out->passes[--i];
          if (pass.term > 8) {
            const uint32_t need = out->mono_data ? 4 : 8;
            if (p + need > payload.size()) [[unlikely]] return false;
            pass.samples_a[0] = wp_exp2s(static_cast<int16_t>(le16(payload, p)));
            pass.samples_a[1] = wp_exp2s(static_cast<int16_t>(le16(payload, p + 2)));
            p += 4;
            if (!out->mono_data) {
              pass.samples_b[0] = wp_exp2s(static_cast<int16_t>(le16(payload, p)));
              pass.samples_b[1] = wp_exp2s(static_cast<int16_t>(le16(payload, p + 2)));
              p += 4;
            }
          } else if (pass.term < 0) {
            if (p + 4 > payload.size()) [[unlikely]] return false;
            pass.samples_a[0] = wp_exp2s(static_cast<int16_t>(le16(payload, p)));
            pass.samples_b[0] = wp_exp2s(static_cast<int16_t>(le16(payload, p + 2)));
            p += 4;
          } else {
            const uint32_t need = out->mono_data ? 2 : 4;
            for (uint32_t m = 0; m < static_cast<uint32_t>(pass.term); ++m) {
              if (p + need > payload.size()) [[unlikely]] return false;
              pass.samples_a[m] = wp_exp2s(static_cast<int16_t>(le16(payload, p)));
              p += 2;
              if (!out->mono_data) {
                pass.samples_b[m] = wp_exp2s(static_cast<int16_t>(le16(payload, p)));
                p += 2;
              }
            }
          }
        }
        if (p != payload.size()) [[unlikely]] return false;
        break;
      }

      case kIdEntropyVars: {
        const uint32_t wanted = out->mono_data ? 6 : 12;
        if (payload.size() != wanted) [[unlikely]] return false;
        for (uint32_t c = 0; c < (out->mono_data ? 1u : 2u); ++c)
          for (uint32_t m = 0; m < 3; ++m) {
            const uint32_t log = uint32_t{payload[c * 6 + m * 2]} | (uint32_t{payload[c * 6 + m * 2 + 1]} << 8);
            out->median[c][m] = static_cast<uint32_t>(wp_exp2s(static_cast<int32_t>(log)));
          }
        out->median_bytes = wanted;
        break;
      }

      case kIdInt32Info:
        if (payload.size() != 4) [[unlikely]] return false;
        out->int32_sent_bits = payload[0];
        out->int32_zeros = payload[1];
        out->int32_ones = payload[2];
        out->int32_dups = payload[3];
        break;

      case kIdWvBitstream:
        if (payload.size() == 0 || (payload.size() & 1) != 0) [[unlikely]] return false;
        out->wv_bits = payload;
        break;

      case kIdWvxBitstream:
      case kIdWvxNewBitstream:
        if (payload.size() <= 4 || (payload.size() & 1) != 0) [[unlikely]] return false;
        out->has_wvx = true;
        out->wvx_new = id == kIdWvxNewBitstream;
        out->wvx_crc = le32(payload, 0);
        out->wvx_bits = payload.subview(4);
        break;

      case kIdChannelInfo:
        if (payload.size() == 0 || payload.size() > 7) [[unlikely]] return false;
        if (payload[0] > 2) [[unlikely]] return false;   // mono and stereo only
        break;

      case kIdSampleRate:
        if (payload.size() != 3 && payload.size() != 4) [[unlikely]] return false;
        out->sample_rate_field = uint32_t{payload[0]} | (uint32_t{payload[1]} << 8) | (uint32_t{payload[2]} << 16);
        if (payload.size() == 4) out->sample_rate_field |= (uint32_t{payload[3]} & 0x7Fu) << 24;
        out->has_sample_rate = true;
        break;

      default:
        if ((id & kIdOptional) == 0) [[unlikely]] return false;
        break;
    }
  }
  return at == block.size();
}

uint32_t decode_words(const Block& block, ConstByteView bitstream, int32_t* values) {
  BitReader reader(bitstream);
  uint32_t med[2][3];
  for (uint32_t c = 0; c < 2; ++c)
    for (uint32_t m = 0; m < 3; ++m) med[c][m] = block.median[c][m];

  bool holding_zero = false, holding_one = false;
  uint32_t zeros_acc = 0;
  const uint32_t channel_count = block.mono_data ? 1u : 2u;
  const uint32_t total = block.block_samples * channel_count;
  uint32_t at = 0;

  while (at < total) {
    uint32_t channel = block.mono_data ? 0u : (at & 1u);

    if (holding_zero) {
      holding_zero = false;
      const uint32_t low = reader.read_code(get_med(med[channel], 0) - 1);
      dec_med(med[channel], 0, 128);
      const bool sign = reader.bit();
      values[at++] = sign ? ~static_cast<int32_t>(low) : static_cast<int32_t>(low);
      continue;
    }

    if (med[0][0] < 2 && !holding_one && med[1][0] < 2) {
      if (zeros_acc) {
        if (--zeros_acc) {
          values[at++] = 0;
          continue;
        }
      } else {
        uint32_t run = 0;
        if (!read_run_length(reader, &run)) [[unlikely]] return 0;
        zeros_acc = run;
        if (zeros_acc) {
          for (uint32_t c = 0; c < 2; ++c)
            for (uint32_t m = 0; m < 3; ++m) med[c][m] = 0;
          values[at++] = 0;
          continue;
        }
      }
    }

    uint32_t ones_count = 0;
    for (;;) {
      bool b = false;
      if (!reader.bit(&b)) [[unlikely]] return 0;
      if (!b) break;
      if (ones_count == 16) [[unlikely]] return 0;
      ++ones_count;
    }
    if (ones_count == 16) {
      uint32_t extra = 0;
      if (!read_run_length(reader, &extra)) [[unlikely]] return 0;
      if (extra > 0x7FFFFFF0u) [[unlikely]] return 0;
      ones_count = extra + 16;
    }

    const bool old_one = holding_one;
    holding_one = (ones_count & 1) != 0;
    holding_zero = (ones_count & 1) == 0;
    ones_count = (ones_count >> 1) + (old_one ? 1u : 0u);

    channel = block.mono_data ? 0u : (at & 1u);
    uint32_t low = 0, high = 0;
    if (ones_count == 0) {
      low = 0;
      high = get_med(med[channel], 0) - 1;
      dec_med(med[channel], 0, 128);
    } else {
      low = get_med(med[channel], 0);
      inc_med(med[channel], 0, 128);
      if (ones_count == 1) {
        high = low + get_med(med[channel], 1) - 1;
        dec_med(med[channel], 1, 64);
      } else {
        low += get_med(med[channel], 1);
        inc_med(med[channel], 1, 64);
        if (ones_count == 2) {
          high = low + get_med(med[channel], 2) - 1;
          dec_med(med[channel], 2, 32);
        } else {
          low += (ones_count - 2) * get_med(med[channel], 2);
          high = low + get_med(med[channel], 2) - 1;
          inc_med(med[channel], 2, 32);
        }
      }
    }
    low &= 0x7FFFFFFFu;
    high &= 0x7FFFFFFFu;
    if (low > high) high = low;
    const uint32_t value = low + reader.read_code(high - low);
    const bool sign = reader.bit();
    values[at++] = sign ? ~static_cast<int32_t>(value) : static_cast<int32_t>(value);
    if (reader.failed()) [[unlikely]] return 0;
  }
  return reader.failed() ? 0 : total;
}

void decorrelate(Block& block, int32_t* values) {
  const uint32_t samples = block.block_samples;
  for (uint32_t pass_index = 0; pass_index < block.term_count; ++pass_index) {
    DecorrPass& pass = block.passes[pass_index];
    const int32_t term = pass.term, delta = pass.delta;

    if (block.mono_data) {
      if (term > 8) {
        for (uint32_t i = 0; i < samples; ++i) {
          const int32_t residual = values[i];
          const int32_t source = term & 1 ? wrap32(uint64_t{2} * uint32_t(pass.samples_a[0]) - uint32_t(pass.samples_a[1]))
                                          : wrap32(uint64_t{3} * uint32_t(pass.samples_a[0]) - uint32_t(pass.samples_a[1])) >> 1;
          pass.samples_a[1] = pass.samples_a[0];
          const int32_t result = wrap32(uint64_t{uint32_t(residual)} + uint32_t(apply_weight(pass.weight_a, source)));
          pass.weight_a = update_weight(pass.weight_a, delta, source, residual, false);
          pass.samples_a[0] = values[i] = result;
        }
      } else {
        uint32_t m = 0, k = static_cast<uint32_t>(term) & 7u;
        for (uint32_t i = 0; i < samples; ++i) {
          const int32_t residual = values[i];
          const int32_t source = pass.samples_a[m];
          const int32_t result = wrap32(uint64_t{uint32_t(residual)} + uint32_t(apply_weight(pass.weight_a, source)));
          pass.weight_a = update_weight(pass.weight_a, delta, source, residual, false);
          pass.samples_a[k] = values[i] = result;
          m = (m + 1) & 7u;
          k = (k + 1) & 7u;
        }
      }
      continue;
    }

    if (term > 8) {
      for (uint32_t i = 0; i < samples; ++i) {
        const int32_t a = values[2 * i], b = values[2 * i + 1];
        const int32_t source_a = term & 1 ? wrap32(uint64_t{2} * uint32_t(pass.samples_a[0]) - uint32_t(pass.samples_a[1]))
                                          : wrap32(uint64_t{3} * uint32_t(pass.samples_a[0]) - uint32_t(pass.samples_a[1])) >> 1;
        pass.samples_a[1] = pass.samples_a[0];
        const int32_t result_a = wrap32(uint64_t{uint32_t(a)} + uint32_t(apply_weight(pass.weight_a, source_a)));
        pass.weight_a = update_weight(pass.weight_a, delta, source_a, a, false);
        pass.samples_a[0] = values[2 * i] = result_a;

        const int32_t source_b = term & 1 ? wrap32(uint64_t{2} * uint32_t(pass.samples_b[0]) - uint32_t(pass.samples_b[1]))
                                          : wrap32(uint64_t{3} * uint32_t(pass.samples_b[0]) - uint32_t(pass.samples_b[1])) >> 1;
        pass.samples_b[1] = pass.samples_b[0];
        const int32_t result_b = wrap32(uint64_t{uint32_t(b)} + uint32_t(apply_weight(pass.weight_b, source_b)));
        pass.weight_b = update_weight(pass.weight_b, delta, source_b, b, false);
        pass.samples_b[0] = values[2 * i + 1] = result_b;
      }
    } else if (term > 0) {
      uint32_t m = 0, k = static_cast<uint32_t>(term) & 7u;
      for (uint32_t i = 0; i < samples; ++i) {
        const int32_t a = values[2 * i], b = values[2 * i + 1];
        const int32_t source_a = pass.samples_a[m];
        const int32_t result_a = wrap32(uint64_t{uint32_t(a)} + uint32_t(apply_weight(pass.weight_a, source_a)));
        pass.weight_a = update_weight(pass.weight_a, delta, source_a, a, false);
        pass.samples_a[k] = values[2 * i] = result_a;

        const int32_t source_b = pass.samples_b[m];
        const int32_t result_b = wrap32(uint64_t{uint32_t(b)} + uint32_t(apply_weight(pass.weight_b, source_b)));
        pass.weight_b = update_weight(pass.weight_b, delta, source_b, b, false);
        pass.samples_b[k] = values[2 * i + 1] = result_b;
        m = (m + 1) & 7u;
        k = (k + 1) & 7u;
      }
    } else if (term == -1) {
      for (uint32_t i = 0; i < samples; ++i) {
        const int32_t a = values[2 * i], b = values[2 * i + 1];
        const int32_t result_a = wrap32(uint64_t{uint32_t(a)} + uint32_t(apply_weight(pass.weight_a, pass.samples_a[0])));
        pass.weight_a = update_weight(pass.weight_a, delta, pass.samples_a[0], a, true);
        values[2 * i] = result_a;
        const int32_t result_b = wrap32(uint64_t{uint32_t(b)} + uint32_t(apply_weight(pass.weight_b, result_a)));
        pass.weight_b = update_weight(pass.weight_b, delta, result_a, b, true);
        pass.samples_a[0] = values[2 * i + 1] = result_b;
      }
    } else if (term == -2) {
      for (uint32_t i = 0; i < samples; ++i) {
        const int32_t a = values[2 * i], b = values[2 * i + 1];
        const int32_t result_b = wrap32(uint64_t{uint32_t(b)} + uint32_t(apply_weight(pass.weight_b, pass.samples_b[0])));
        pass.weight_b = update_weight(pass.weight_b, delta, pass.samples_b[0], b, true);
        values[2 * i + 1] = result_b;
        const int32_t result_a = wrap32(uint64_t{uint32_t(a)} + uint32_t(apply_weight(pass.weight_a, result_b)));
        pass.weight_a = update_weight(pass.weight_a, delta, result_b, a, true);
        pass.samples_b[0] = values[2 * i] = result_a;
      }
    } else {   // term == -3
      for (uint32_t i = 0; i < samples; ++i) {
        const int32_t a = values[2 * i], b = values[2 * i + 1];
        const int32_t result_a = wrap32(uint64_t{uint32_t(a)} + uint32_t(apply_weight(pass.weight_a, pass.samples_a[0])));
        pass.weight_a = update_weight(pass.weight_a, delta, pass.samples_a[0], a, true);
        const int32_t result_b = wrap32(uint64_t{uint32_t(b)} + uint32_t(apply_weight(pass.weight_b, pass.samples_b[0])));
        pass.weight_b = update_weight(pass.weight_b, delta, pass.samples_b[0], b, true);
        values[2 * i] = result_a;
        values[2 * i + 1] = result_b;
        pass.samples_b[0] = result_a;
        pass.samples_a[0] = result_b;
      }
    }
  }
}

// Converts a decoded block's integer values to 16-bit output samples and appends them to `pcm`.
bool finish_samples(const Block& block, int32_t* values, ByteBuffer* pcm) {
  uint32_t sent_bits = block.int32_sent_bits & 31, zeros = block.int32_zeros & 31;
  uint32_t ones = block.int32_ones & 31, dups = block.int32_dups & 31;
  uint32_t shift = (block.flags & kShiftMask) >> kShiftLsb;
  const uint32_t value_count = block.block_samples * (block.mono_data ? 1u : 2u);

  if (block.int32_data || block.flags & kInt32Data) {
    if (block.has_wvx) {
      BitReader wvx(block.wvx_bits);
      uint32_t max_width = 0;
      if (block.wvx_new) max_width = wvx.bits(5) & 31;
      uint32_t crc_x = 0xFFFFFFFFu;
      for (uint32_t i = 0; i < value_count; ++i) {
        uint32_t x = static_cast<uint32_t>(values[i]);
        if (sent_bits) {
          if (max_width) {
            const uint32_t pvalue = values[i] < 0 ? ~x : x;
            const uint32_t width = bit_length(pvalue) + sent_bits;
            int32_t bits_to_read = static_cast<int32_t>(sent_bits);
            if (width <= max_width || (bits_to_read -= static_cast<int32_t>(width - max_width)) > 0) {
              if (bits_to_read > static_cast<int32_t>(sent_bits)) bits_to_read = static_cast<int32_t>(sent_bits);
              const uint32_t n = static_cast<uint32_t>(bits_to_read);
              const uint32_t data = n ? wvx.bits(n) : 0;
              const uint32_t mask = n ? ((uint32_t{1} << n) - 1) : 0;
              x = (((x << n) | (data & mask)) << (sent_bits - n));
            } else {
              x <<= sent_bits;
            }
          } else {
            const uint32_t data = wvx.bits(sent_bits);
            const uint32_t mask = (uint32_t{1} << sent_bits) - 1;
            x = (x << sent_bits) | (data & mask);
          }
        }
        if (zeros) {
          x <<= zeros;
        } else if (ones) {
          x = ((x + 1) << ones) - 1;
        } else if (dups) {
          const uint32_t bit = x & 1;
          x = ((x + bit) << dups) - bit;
        }
        crc_x = crc_x * 9 + (x & 0xFFFFu) * 3 + ((x >> 16) & 0xFFFFu);
        values[i] = static_cast<int32_t>(x);
      }
      if (wvx.failed()) [[unlikely]] return false;
      if (crc_x != block.wvx_crc) [[unlikely]] return false;
    } else if (sent_bits == 0 && (zeros + ones + dups) != 0) {
      for (uint32_t i = 0; i < value_count; ++i) {
        uint32_t x = static_cast<uint32_t>(values[i]);
        if (zeros) {
          x <<= zeros;
        } else if (ones) {
          x = ((x + 1) << ones) - 1;
        } else {
          const uint32_t bit = x & 1;
          x = ((x + bit) << dups) - bit;
        }
        values[i] = static_cast<int32_t>(x);
      }
    } else {
      shift += zeros + sent_bits + ones + dups;
    }
  }
  shift &= 31;
  if (shift) {
    for (uint32_t i = 0; i < value_count; ++i) values[i] = static_cast<int32_t>(static_cast<uint32_t>(values[i]) << shift);
  }

  const uint32_t bytes = block.bytes_per_sample;
  auto to_16 = [bytes](int32_t x) -> int16_t {
    int64_t v = x;
    if (bytes == 1)
      v <<= 8;
    else if (bytes == 3)
      v >>= 8;
    else if (bytes >= 4)
      v >>= 16;
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    return static_cast<int16_t>(v);
  };

  for (uint32_t i = 0; i < block.block_samples; ++i) {
    if (block.out_channels == 1) {
      if (!pcm->put16(static_cast<uint16_t>(to_16(values[i])))) [[unlikely]] return false;
    } else if (block.mono_data) {   // false stereo: one channel copied to both
      const int16_t s = to_16(values[i]);
      if (!pcm->put16(static_cast<uint16_t>(s)) || !pcm->put16(static_cast<uint16_t>(s))) [[unlikely]] return false;
    } else {
      if (!pcm->put16(static_cast<uint16_t>(to_16(values[2 * i])))) [[unlikely]] return false;
      if (!pcm->put16(static_cast<uint16_t>(to_16(values[2 * i + 1])))) [[unlikely]] return false;
    }
  }
  return true;
}

bool decode_block(ConstByteView block_data, uint32_t expected_channels, uint32_t* known_rate, uint32_t* out_channels, AudioData* out,
                  ByteBuffer* pcm, uint64_t* frames_done) {
  if (block_data.size() < kHeaderBytes || !tag_is(block_data, 0, "wvpk")) [[unlikely]] return false;
  const uint32_t ck_size = le32(block_data, 4);
  if (ck_size < 24 || (ck_size & 1) != 0 || uint64_t{ck_size} + 8 > block_data.size() || ck_size > (1u << 20)) [[unlikely]] return false;
  const uint64_t total = uint64_t{ck_size} + 8;
  ConstByteView block_view = block_data.subview(0, total);
  const uint16_t version = le16(block_view, 8);
  if (version < 0x402 || version > 0x410) [[unlikely]] return false;

  Block block;
  block.version = version;
  block.flags = le32(block_view, 24);
  block.crc = le32(block_view, 28);
  block.block_samples = le32(block_view, 20);
  block.block_index = le32(block_view, 16);
  block.blocks = 0;   // (not used; multichannel sets are refused below)

  if (block.block_samples == 0) return true;   // metadata-only block
  if (block.block_samples > kMaxBlockSamples) [[unlikely]] return false;
  if ((block.flags & kDsdFlag) || (block.flags & kFloatData) || (block.flags & kHybridFlag)) [[unlikely]] return false;
  if ((block.flags & (kInitialBlock | kFinalBlock)) != (kInitialBlock | kFinalBlock)) [[unlikely]] return false;   // multichannel sets

  const bool mono_flag = (block.flags & kMonoFlag) != 0;
  const bool false_stereo = (block.flags & kFalseStereo) != 0;
  block.mono_data = mono_flag || false_stereo;
  block.out_channels = mono_flag ? 1u : 2u;
  block.bytes_per_sample = (block.flags & kBytesStored) + 1;
  block.joint_stereo = (block.flags & kJointStereo) != 0;
  block.int32_data = (block.flags & kInt32Data) != 0;

  if (*out_channels != 0 && *out_channels != block.out_channels) [[unlikely]] return false;
  if (expected_channels != 0 && expected_channels != block.out_channels) [[unlikely]] return false;

  const uint32_t rate_index = (block.flags & kSrateMask) >> kSrateLsb;
  uint32_t rate = rate_index < 15 ? kSampleRates[rate_index] : 0;
  if (!parse_metadata(block_view, &block)) [[unlikely]] return false;
  if (block.has_sample_rate) rate = block.sample_rate_field;
  if (rate == 0) rate = *known_rate;
  if (rate == 0 || rate > 0x7FFFFFFFu) [[unlikely]] return false;
  if (*known_rate != 0 && *known_rate != rate) [[unlikely]] return false;
  *known_rate = rate;
  block.sample_rate = rate;
  if (block.block_samples == 0 || block.wv_bits.size() == 0) [[unlikely]] return false;

  const uint32_t value_count = block.block_samples * (block.mono_data ? 1u : 2u);
  ArrayView<int32_t> values = allocate_view<int32_t>(out->allocator(), value_count);
  if (values.empty()) [[unlikely]] return false;

  bool ok = false;
  do {
    if (decode_words(block, block.wv_bits, values.data()) != value_count) break;
    decorrelate(block, values.data());

    uint32_t crc = 0xFFFFFFFFu;
    if (block.mono_data) {
      for (uint32_t i = 0; i < block.block_samples; ++i) crc = crc * 3 + static_cast<uint32_t>(values[i]);
    } else {
      if (block.joint_stereo) {
        for (uint32_t i = 0; i < block.block_samples; ++i) {
          const int32_t mid = values[2 * i], side_in = values[2 * i + 1];
          const int32_t side = wrap32(uint64_t{uint32_t(side_in)} - uint32_t(mid >> 1));
          const int32_t left = wrap32(uint64_t{uint32_t(mid)} + uint32_t(side));
          values[2 * i] = left;
          values[2 * i + 1] = side;
        }
      }
      for (uint32_t i = 0; i < block.block_samples; ++i)
        crc = crc * 9 + static_cast<uint32_t>(values[2 * i]) * 3 + static_cast<uint32_t>(values[2 * i + 1]);
    }
    if (crc != block.crc) [[unlikely]] break;

    if (!finish_samples(block, values.data(), pcm)) [[unlikely]] break;
    if (*frames_done > (uint64_t{1} << 31) - block.block_samples) [[unlikely]] break;
    *frames_done += block.block_samples;
    *out_channels = block.out_channels;
    ok = true;
  } while (false);

  release_view(out->allocator(), values);
  return ok;
}

// ---- Encoding -------------------------------------------------------------------------------

class BitWriter {
 public:
  explicit BitWriter(ByteBuffer* out) : out_(out) {}

  void put(uint64_t value, uint32_t count) {
    if (count == 0) return;
    if (count < 64) value &= (uint64_t{1} << count) - 1;
    uint64_t combined = buffer_ | (value << bits_);
    bits_ += count;
    while (bits_ >= 8) {
      if (!out_->put8(static_cast<uint8_t>(combined & 0xFF))) [[unlikely]] ok_ = false;
      combined >>= 8;
      bits_ -= 8;
    }
    buffer_ = combined;
  }

  void align() {
    if (bits_ != 0) put(0, 8 - bits_);
  }

  bool ok() const { return ok_; }

 private:
  ByteBuffer* out_;
  uint64_t buffer_ = 0;
  uint32_t bits_ = 0;
  bool ok_ = true;
};

class EntropyEncoder {
 public:
  explicit EntropyEncoder(ByteBuffer* out) : writer_(out) {}

  bool put(int16_t sample, uint32_t channel) {
    const bool nonzero = sample != 0;
    const bool sign = sample < 0;
    uint32_t value = sign ? static_cast<uint32_t>(~static_cast<int32_t>(sample)) : static_cast<uint32_t>(sample);

    if (median_[0][0] < 2 && !holding_zero_ && median_[1][0] < 2) {
      if (zeros_acc_) {
        if (nonzero) {
          flush();
        } else {
          ++zeros_acc_;
          return writer_.ok();
        }
      } else if (nonzero) {
        writer_.put(0, 1);   // no run of zeros
      } else {
        for (uint32_t c = 0; c < 2; ++c)
          for (uint32_t m = 0; m < 3; ++m) median_[c][m] = 0;
        zeros_acc_ = 1;
        return writer_.ok();
      }
    }

    uint32_t ones = 0, low = 0, high = 0;
    uint32_t* med = median_[channel];
    if (value < get_med(med, 0)) {
      ones = low = 0;
      high = get_med(med, 0) - 1;
      dec_med(med, 0, 128);
    } else {
      low = get_med(med, 0);
      inc_med(med, 0, 128);
      if (value - low < get_med(med, 1)) {
        ones = 1;
        high = low + get_med(med, 1) - 1;
        dec_med(med, 1, 64);
      } else {
        low += get_med(med, 1);
        inc_med(med, 1, 64);
        if (value - low < get_med(med, 2)) {
          ones = 2;
          high = low + get_med(med, 2) - 1;
          dec_med(med, 2, 32);
        } else {
          ones = 2 + (value - low) / get_med(med, 2);
          low += (ones - 2) * get_med(med, 2);
          high = low + get_med(med, 2) - 1;
          inc_med(med, 2, 32);
        }
      }
    }

    if (holding_zero_) {
      if (ones != 0) ++holding_one_;
      flush();
      if (ones != 0) {
        holding_zero_ = true;
        --ones;
      } else {
        holding_zero_ = false;
      }
    } else {
      holding_zero_ = true;
    }
    holding_one_ = ones * 2;

    if (high != low) {
      const uint32_t maxcode = high - low, code = value - low;
      const uint32_t count = bit_length(maxcode);
      if (count > 31) [[unlikely]] return false;
      const uint64_t extras = (uint64_t{1} << count) - maxcode - 1;
      if (code < extras) {
        pend_ |= uint64_t{code} << pend_count_;
        pend_count_ += count - 1;
      } else {
        const uint32_t adjusted = static_cast<uint32_t>(code + extras);
        pend_ |= uint64_t{adjusted >> 1} << pend_count_;
        pend_count_ += count - 1;
        pend_ |= uint64_t{adjusted & 1} << pend_count_;
        ++pend_count_;
      }
    }
    pend_ |= uint64_t{sign ? 1u : 0u} << pend_count_;
    ++pend_count_;
    if (pend_count_ > 62) [[unlikely]] return false;
    if (!holding_zero_) flush();
    return writer_.ok();
  }

  bool finish() {
    flush();
    writer_.align();
    return writer_.ok();
  }

 private:
  void flush() {
    if (zeros_acc_) {
      const uint32_t value = zeros_acc_;
      const uint32_t cbits = bit_length(value);
      for (uint32_t i = 0; i < cbits; ++i) writer_.put(1, 1);
      writer_.put(0, 1);
      uint32_t z = value;
      while (z > 1) {
        writer_.put(z & 1, 1);
        z >>= 1;
      }
      zeros_acc_ = 0;
    }
    if (holding_one_) {
      if (holding_one_ >= 16) {
        writer_.put((uint32_t{1} << 16) - 1, 17);
        uint32_t h = holding_one_ - 16;
        const uint32_t cbits = bit_length(h);
        for (uint32_t i = 0; i < cbits; ++i) writer_.put(1, 1);
        writer_.put(0, 1);
        while (h > 1) {
          writer_.put(h & 1, 1);
          h >>= 1;
        }
        holding_zero_ = false;
      } else {
        writer_.put((uint64_t{1} << holding_one_) - 1, holding_one_);
      }
      holding_one_ = 0;
    }
    if (holding_zero_) {
      writer_.put(0, 1);
      holding_zero_ = false;
    }
    if (pend_count_) {
      writer_.put(pend_, pend_count_);
      pend_ = 0;
      pend_count_ = 0;
    }
  }

  BitWriter writer_;
  uint32_t median_[2][3] = {};
  bool holding_zero_ = false;
  uint32_t holding_one_ = 0;
  uint32_t zeros_acc_ = 0;
  uint64_t pend_ = 0;
  uint32_t pend_count_ = 0;
};

bool put_metadata(ByteBuffer* out, uint32_t id, ConstByteView payload) {
  const bool odd = (payload.size() & 1) != 0;
  const uint64_t padded = payload.size() + (odd ? 1 : 0);
  const uint64_t words = padded / 2;
  if (words > 0xFFFFFF) [[unlikely]] return false;
  const bool large = words > 0xFF;
  uint32_t header = id | (odd ? 0x40 : 0) | (large ? 0x80 : 0);
  if (!out->put8(static_cast<uint8_t>(header))) [[unlikely]] return false;
  if (large) {
    if (!out->put8(static_cast<uint8_t>(words & 0xFF)) || !out->put8(static_cast<uint8_t>((words >> 8) & 0xFF)) ||
        !out->put8(static_cast<uint8_t>((words >> 16) & 0xFF)))
      [[unlikely]] return false;
  } else {
    if (!out->put8(static_cast<uint8_t>(words))) [[unlikely]] return false;
  }
  if (!out->append(payload)) [[unlikely]] return false;
  if (odd && !out->put8(0)) [[unlikely]] return false;
  return true;
}

bool put_u32(ByteBuffer* out, uint32_t v) {
  return out->put8(static_cast<uint8_t>(v & 0xFF)) && out->put8(static_cast<uint8_t>((v >> 8) & 0xFF)) &&
         out->put8(static_cast<uint8_t>((v >> 16) & 0xFF)) && out->put8(static_cast<uint8_t>((v >> 24) & 0xFF));
}

}  // namespace

bool looks_like_wavpack(ConstByteView data) {
  if (data.size() < kHeaderBytes || !tag_is(data, 0, "wvpk")) return false;
  const uint32_t ck_size = le32(data, 4);
  if (ck_size < 24 || (ck_size & 1) != 0) return false;
  const uint16_t version = le16(data, 8);
  return version >= 0x402 && version <= 0x410;
}

bool decode_wavpack(ConstByteView data, AudioData* out) {
  if (!out) return false;
  out->clear();
  if (!looks_like_wavpack(data)) return false;

  allocators::IAllocator& allocator = out->allocator();
  ByteBuffer pcm(allocator);
  uint64_t at = 0;
  uint64_t frames_done = 0;
  uint32_t channels = 0, rate = 0;
  uint32_t audio_blocks = 0;

  while (at + kHeaderBytes <= data.size() && tag_is(data, at, "wvpk")) {
    const uint32_t ck_size = le32(data, at + 4);
    if (ck_size < 24 || (ck_size & 1) != 0) [[unlikely]] return false;
    const uint64_t total = uint64_t{ck_size} + 8;
    if (at + total > data.size()) [[unlikely]] return false;
    const uint32_t samples = le32(data, at + 20);
    if (samples == 0) {
      at += total;
      continue;
    }
    if (!decode_block(data.subview(at, total), channels, &rate, &channels, out, &pcm, &frames_done)) [[unlikely]] return false;
    ++audio_blocks;
    at += total;
    if (!pcm.view().size()) [[unlikely]] return false;
  }
  if (audio_blocks == 0 || frames_done == 0 || channels == 0 || rate == 0) [[unlikely]] return false;

  audio::StreamFormat format;
  format.sample_rate = rate;
  format.channels = static_cast<uint8_t>(channels);
  format.type = audio::SampleType::S16;
  if (!format.valid() || pcm.size() != frames_done * channels * 2) [[unlikely]] return false;
  if (!out->create(format, frames_done)) [[unlikely]] return false;
  (void)out->samples().copy_from(ArrayView<const int16_t>(reinterpret_cast<const int16_t*>(pcm.view().data()), frames_done * channels));
  return true;
}

bool encode_wavpack(const AudioData& audio, ByteBuffer* out) {
  if (!out) return false;
  out->clear();
  if (audio.empty()) return false;
  const audio::StreamFormat& f = audio.format();
  const uint32_t channels = f.channels, rate = f.sample_rate;
  if ((channels != 1 && channels != 2) || rate == 0 || rate > 0x7FFFFFFFu || f.type != audio::SampleType::S16) return false;
  const uint64_t frames = audio.frame_count();
  if (frames == 0 || frames > 0xFFFFFFFFull) return false;   // the common header holds 32-bit sample counts

  static const uint8_t kZeroEntropy[12] = {};
  constexpr uint32_t kBlockSamples = 4096;
  uint32_t rate_index = 15;
  for (uint32_t i = 0; i < 15; ++i)
    if (kSampleRates[i] == rate) {
      rate_index = i;
      break;
    }

  allocators::IAllocator& allocator = audio.allocator();
  const ArrayView<const int16_t> samples = audio.samples();

  for (uint64_t start = 0; start < frames; start += kBlockSamples) {
    const uint32_t count = static_cast<uint32_t>(frames - start < kBlockSamples ? frames - start : kBlockSamples);

    uint32_t crc = 0xFFFFFFFFu;
    if (channels == 1) {
      for (uint32_t i = 0; i < count; ++i) crc = crc * 3 + static_cast<uint32_t>(static_cast<int32_t>(samples[start + i]));
    } else {
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t left = static_cast<uint32_t>(static_cast<int32_t>(samples[(start + i) * 2]));
        const uint32_t right = static_cast<uint32_t>(static_cast<int32_t>(samples[(start + i) * 2 + 1]));
        crc = crc * 9 + left * 3 + right;
      }
    }

    ByteBuffer bits(allocator);
    EntropyEncoder encoder(&bits);
    for (uint32_t i = 0; i < count; ++i) {
      if (channels == 1) {
        if (!encoder.put(samples[start + i], 0)) [[unlikely]] {
          out->clear();
          return false;
        }
      } else {
        if (!encoder.put(samples[(start + i) * 2], 0) || !encoder.put(samples[(start + i) * 2 + 1], 1)) [[unlikely]] {
          out->clear();
          return false;
        }
      }
    }
    if (!encoder.finish()) [[unlikely]] {
      out->clear();
      return false;
    }
    if ((bits.size() & 1) != 0 && !bits.put8(0)) [[unlikely]] {   // WavPack requires an even-length audio bitstream sub-block
      out->clear();
      return false;
    }

    ByteBuffer body(allocator);
    // One zero-weight term (term 1, delta 0): residual = sample. It also satisfies decoders that expect term metadata.
    const uint8_t term = 0x06;
    if (!put_metadata(&body, kIdDecorrTerms, ConstByteView(&term, 1)) || !put_metadata(&body, kIdDecorrWeights, ConstByteView()) ||
        !put_metadata(&body, kIdDecorrSamples, ConstByteView())) [[unlikely]] {
      out->clear();
      return false;
    }
    if (rate_index == 15) {
      uint8_t rate_bytes[4] = {static_cast<uint8_t>(rate & 0xFF), static_cast<uint8_t>((rate >> 8) & 0xFF),
                               static_cast<uint8_t>((rate >> 16) & 0xFF), static_cast<uint8_t>((rate >> 24) & 0x7F)};
      const bool four = (rate & 0x7F000000u) != 0;
      if (!put_metadata(&body, kIdSampleRate, ConstByteView(rate_bytes, four ? 4 : 3))) [[unlikely]] {
        out->clear();
        return false;
      }
    }
    if (!put_metadata(&body, kIdEntropyVars, ConstByteView(kZeroEntropy, channels == 1 ? 6 : 12)) ||
        !put_metadata(&body, kIdWvBitstream, bits.view())) [[unlikely]] {
      out->clear();
      return false;
    }

    uint32_t flags = 1u | (channels == 1 ? kMonoFlag : 0u) | kInitialBlock | kFinalBlock | (15u << 18) | (rate_index << kSrateLsb);
    const uint64_t ck_size = 24 + body.size();
    if (ck_size > 0xFFFFFF || ck_size < 24 || (ck_size & 1) != 0) [[unlikely]] {
      out->clear();
      return false;
    }

    const uint64_t total = frames;
    bool ok = out->append(ConstByteView(reinterpret_cast<const uint8_t*>("wvpk"), 4)) && put_u32(out, static_cast<uint32_t>(ck_size)) &&
              out->put8(0x10) && out->put8(0x04) &&   // version 0x0410, little endian
              out->put8(static_cast<uint8_t>((start >> 32) & 0xFF)) && out->put8(static_cast<uint8_t>((total >> 32) & 0xFF)) &&
              put_u32(out, static_cast<uint32_t>(total)) && put_u32(out, static_cast<uint32_t>(start)) && put_u32(out, count) &&
              put_u32(out, flags) && put_u32(out, crc) && out->append(body.view());
    if (!ok) [[unlikely]] {
      out->clear();
      return false;
    }
  }
  return true;
}

}  // namespace media
