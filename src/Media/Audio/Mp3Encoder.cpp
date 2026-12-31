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

// MPEG Audio Layer III (MP3) encoder: long blocks only, MPEG-1 (2 granules of 1152 samples a frame), MPEG-2 and MPEG-2.5
// (1 granule of 576 samples), mono or stereo, constant bitrate. The analysis is the exact transpose of the decoder's synthesis:
// a polyphase filterbank whose impulse responses are measured from media::mp3enc::synth_block (the decoder's own synthesis),
// then a forward 36-point MDCT built from the decoder's IMDCT matrix, inverse antialias, uniform quantisation with global_gain,
// rate control per granule, the standard Huffman tables (the decoder's tables walked by media::mp3enc::build_huffman_codes) and
// big_values covering the spectrum (no count1 region: the unused count1 code stops at part2_3_length). No short blocks and no
// scalefactors: transient noise spread is the trade-off, and quality is that of a plain uniform quantiser (about 16-bit PCM
// levels at the default bitrates). Not done: joint stereo, short blocks, a psychoacoustic model, multi-channel beyond stereo.
#include "Math/FloatMath.hpp"
#include "Media/AudioCodecs.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

namespace mp3enc {
void synth_block(const float* subband, int16_t* pcm, float* state);
void build_huffman_codes(uint32_t* codes);
}  // namespace mp3enc

namespace {

constexpr uint8_t kLinBits[32] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 6, 8, 10, 13, 4, 5, 6, 7, 8, 9, 11, 13};

// Tables that have real codes (the standard leaves tables 4 and 14 unused).
constexpr uint8_t kTables[] = {1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31};

constexpr int kSubbands = 32;
constexpr int kSubbandBlock = 18;
constexpr int kGranuleSamples = kSubbands * kSubbandBlock;  // 576
constexpr int kH = 576;                                   // (the synthesis filter response fits in one 576-sample block)
constexpr float kImpulse = 0.1f;                          // (the strongest impulse that does not clip the int16 synthesis)
constexpr int kMaxHuffmanMagnitude = 15 + (1 << 13) - 1;  // (table 31 escape limit, 8206)

struct BitWriter {
  uint8_t* data = nullptr;
  uint32_t capacity = 0;
  uint64_t bits = 0;
  bool ok = true;
  void put(uint32_t value, int n) {
    if (!ok || n <= 0) return;
    if (bits + static_cast<uint64_t>(n) > static_cast<uint64_t>(capacity) * 8) {
      ok = false;
      return;
    }
    for (int i = n - 1; i >= 0; --i) {
      if ((value >> i) & 1u) data[bits >> 3] |= static_cast<uint8_t>(1u << (7 - (bits & 7)));
      ++bits;
    }
  }
};

// ---- The MP3 IMDCT model (the decoder's imdct36 for long blocks), used to derive the forward MDCT ----
const float kTwid9[18] = {0.73727734f, 0.79335334f, 0.84339145f, 0.88701083f, 0.92387953f, 0.95371695f, 0.97629601f, 0.99144486f, 0.99904822f,
                          0.67559021f, 0.60876143f, 0.53729961f, 0.46174861f, 0.38268343f, 0.30070580f, 0.21643961f, 0.13052619f, 0.04361938f};
const float kMdctWindow[18] = {0.99904822f, 0.99144486f, 0.97629601f, 0.95371695f, 0.92387953f, 0.88701083f, 0.84339145f, 0.79335334f, 0.73727734f,
                               0.04361938f, 0.13052619f, 0.21643961f, 0.30070580f, 0.38268343f, 0.46174861f, 0.53729961f, 0.60876143f, 0.67559021f};
const float kAntialias0[8] = {0.85749293f, 0.88174200f, 0.94962865f, 0.98331459f, 0.99551782f, 0.99916056f, 0.99989920f, 0.99999316f};
const float kAntialias1[8] = {0.51449576f, 0.47173197f, 0.31337745f, 0.18191320f, 0.09457419f, 0.04096558f, 0.01419856f, 0.00369997f};

void dct3_9(float* y) {
  float s0 = y[0], s2 = y[2], s4 = y[4], s6 = y[6], s8 = y[8];
  float t0 = s0 + s6 * 0.5f;
  s0 -= s6;
  float t4 = (s4 + s2) * 0.93969262f, t2 = (s8 + s2) * 0.76604444f;
  s6 = (s4 - s8) * 0.17364818f;
  s4 += s8 - s2;
  s2 = s0 - s4 * 0.5f;
  y[4] = s4 + s0;
  s8 = t0 - t2 + s6;
  s0 = t0 - t4 + t2;
  s4 = t0 + t4 - s6;
  float s1 = y[1], s3 = y[3], s5 = y[5], s7 = y[7];
  s3 *= 0.86602540f;
  t0 = (s5 + s1) * 0.98480775f;
  t4 = (s5 - s7) * 0.34202014f;
  t2 = (s1 + s7) * 0.64278761f;
  s1 = (s1 - s5 - s7) * 0.86602540f;
  s5 = t0 - s3 - t2;
  s7 = t4 - s3 - t0;
  s3 = t4 + s3 - t2;
  y[0] = s4 - s7;
  y[1] = s2 + s1;
  y[2] = s0 - s3;
  y[3] = s8 + s5;
  y[5] = s8 - s5;
  y[6] = s0 + s3;
  y[7] = s2 - s1;
  y[8] = s4 + s7;
}

void imdct_model(const float in[18], const float overlap[9], float out[18], float next_overlap[9]) {
  float co[9], si[9];
  co[0] = -in[0];
  si[0] = in[17];
  for (int i = 0; i < 4; ++i) {
    si[8 - 2 * i] = in[4 * i + 1] - in[4 * i + 2];
    co[1 + 2 * i] = in[4 * i + 1] + in[4 * i + 2];
    si[7 - 2 * i] = in[4 * i + 4] - in[4 * i + 3];
    co[2 + 2 * i] = -(in[4 * i + 3] + in[4 * i + 4]);
  }
  dct3_9(co);
  dct3_9(si);
  for (int i = 1; i < 9; i += 2) si[i] = -si[i];
  for (int i = 0; i < 9; ++i) {
    const float o = overlap[i];
    const float sum = co[i] * kTwid9[9 + i] + si[i] * kTwid9[i];
    next_overlap[i] = co[i] * kTwid9[i] - si[i] * kTwid9[9 + i];
    out[i] = o * kMdctWindow[i] - sum * kMdctWindow[9 + i];
    out[17 - i] = o * kMdctWindow[9 + i] + sum * kMdctWindow[i];
  }
}

// The forward matrix for one block: c = (B0^T s_m + B1^T s_{m+1}) / 9, the transpose of the decoder's lapped IMDCT.
struct ForwardMdct {
  float b0[18][18];
  float b1[18][18];
  void build() {
    float state[9][18];
    for (int j = 0; j < 18; ++j) {
      float in[18] = {}, ovl[9] = {}, out[18], next[9];
      in[j] = 1;
      imdct_model(in, ovl, out, next);
      for (int i = 0; i < 18; ++i) b0[i][j] = out[i];
      for (int i = 0; i < 9; ++i) state[i][j] = next[i];
    }
    float b1small[18][9];
    for (int j = 0; j < 9; ++j) {
      float in[18] = {}, ovl[9] = {}, out[18], next[9];
      ovl[j] = 1;
      imdct_model(in, ovl, out, next);
      for (int i = 0; i < 18; ++i) b1small[i][j] = out[i];
    }
    for (int i = 0; i < 18; ++i)
      for (int j = 0; j < 18; ++j) {
        float sum = 0;
        for (int k = 0; k < 9; ++k) sum += b1small[i][k] * state[k][j];
        b1[i][j] = sum;
      }
  }
  void forward(const float* subbands, int subband, const float* current, const float* next, float* out) const {
    (void)subbands;
    for (int i = 0; i < 18; ++i) {
      float sum = 0;
      for (int k = 0; k < 18; ++k) sum += b0[k][i] * current[subband * 18 + k] + b1[k][i] * next[subband * 18 + k];
      out[subband * 18 + i] = sum * (1.0f / 9.0f);
    }
  }
};

// ---- The MP3 header and bitrate tables ----
struct VersionInfo {
  uint32_t version_bits;  // 3 MPEG-1, 2 MPEG-2, 0 MPEG-2.5
  uint32_t rate_index;
  bool mpeg1;
};
bool version_for_rate(uint32_t rate, VersionInfo* v) {
  switch (rate) {
    case 44100: *v = {3, 0, true}; return true;
    case 48000: *v = {3, 1, true}; return true;
    case 32000: *v = {3, 2, true}; return true;
    case 22050: *v = {2, 0, false}; return true;
    case 24000: *v = {2, 1, false}; return true;
    case 16000: *v = {2, 2, false}; return true;
    case 11025: *v = {0, 0, false}; return true;
    case 12000: *v = {0, 1, false}; return true;
    case 8000: *v = {0, 2, false}; return true;
    default: return false;
  }
}

const uint16_t kBitratesMpeg1[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
const uint16_t kBitratesLsf[15] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};

uint8_t bitrate_index(uint32_t kbps, bool mpeg1) {
  const uint16_t* table = mpeg1 ? kBitratesMpeg1 : kBitratesLsf;
  for (uint8_t i = 1; i < 15; ++i)
    if (table[i] == kbps) return i;
  return 0;
}
uint32_t bitrate_kbps(uint8_t index, bool mpeg1) { return (mpeg1 ? kBitratesMpeg1 : kBitratesLsf)[index]; }

// ---- Quantisation and rate control ----
struct Quantized {
  int16_t q[576];
  uint16_t big_values = 0;
  uint8_t table = 0;
  uint8_t gain = 0;
  uint32_t bits = 0;
};

bool quantize(const float* x, int gain, int16_t* q) {
  // The decoder's gain for a granule with no scalefactors: 2^((global_gain - 214) / 4), and value = gain * q^(4/3).
  const double g = fmath::exp((gain - 214) * 0.17328679513998632);
  const double inv = 1.0 / g;
  bool clipped = false;
  for (int i = 0; i < 576; ++i) {
    const double v = x[i];
    const double a = (v < 0 ? -v : v) * inv;
    int mag = 0;
    if (a > 0) {
      const double root = fmath::sqrt(a);
      const double qd = fmath::sqrt(a * root);  // a^(3/4)
      mag = static_cast<int>(qd + 0.5);
      if (mag > kMaxHuffmanMagnitude) {
        mag = kMaxHuffmanMagnitude;
        clipped = true;
      }
    }
    q[i] = static_cast<int16_t>(v < 0 ? -mag : mag);
  }
  return !clipped;
}

uint16_t big_values_for(const int16_t* q) {
  for (int i = 575; i >= 0; --i)
    if (q[i] != 0) return static_cast<uint16_t>(i / 2 + 1);
  return 0;
}

bool pair_cost(const uint32_t* codes, int table, int a, int b, uint32_t* bits) {
  const int lin = kLinBits[table];
  if (lin == 0) {
    if (a > 15 || b > 15) return false;
  } else {
    const int max = 15 + ((1 << lin) - 1);
    if (a > max || b > max) return false;
  }
  const int ka = a > 15 ? 15 : a, kb = b > 15 ? 15 : b;
  const uint32_t entry = codes[table * 256 + ((ka << 4) | kb)];
  if (entry == 0) return false;
  uint32_t n = entry >> 24;
  if (a) ++n;
  if (b) ++n;
  if (lin) {
    if (a >= 15) n += static_cast<uint32_t>(lin);
    if (b >= 15) n += static_cast<uint32_t>(lin);
  }
  *bits += n;
  return true;
}

// The cheapest table for the first `pairs` pairs of q; false if no table can code them.
bool choose_table(const uint32_t* codes, const int16_t* q, uint16_t pairs, uint8_t* table, uint32_t* bits) {
  if (pairs == 0) {
    *table = 0;
    *bits = 0;
    return true;
  }
  uint32_t best = 0xFFFFFFFFu;
  uint8_t best_table = 0;
  for (uint8_t t : kTables) {
    uint32_t cost = 0;
    bool ok = true;
    for (uint16_t i = 0; i < pairs && ok; ++i) {
      int a = q[2 * i], b = q[2 * i + 1];
      if (a < 0) a = -a;
      if (b < 0) b = -b;
      ok = pair_cost(codes, t, a, b, &cost);
      if (cost >= best) {
        ok = false;  // (cannot win any more)
        break;
      }
    }
    if (ok && cost < best) {
      best = cost;
      best_table = t;
    }
  }
  if (best_table == 0) return false;
  *table = best_table;
  *bits = best;
  return true;
}

void evaluate(const uint32_t* codes, const float* x, int gain, Quantized* out) {
  const bool fits = quantize(x, gain, out->q);
  out->gain = static_cast<uint8_t>(gain);
  out->big_values = big_values_for(out->q);
  uint32_t bits = 0;
  uint8_t table = 0;
  if (!fits || !choose_table(codes, out->q, out->big_values, &table, &bits)) {
    out->bits = 0xFFFFFFFFu;
    out->table = 0;
    return;
  }
  out->table = table;
  out->bits = bits;
}

// Quantises one granule/channel within `budget` bits; trailing spectral pairs are dropped if even the coarsest gain is too big.
void choose_granule(const uint32_t* codes, const float* x, uint32_t budget, Quantized* out) {
  if (budget > 4095) budget = 4095;
  Quantized tmp;
  int lo = 0, hi = 255;
  while (lo < hi) {
    const int mid = (lo + hi) / 2;
    evaluate(codes, x, mid, &tmp);
    if (tmp.bits <= budget) hi = mid;
    else lo = mid + 1;
  }
  evaluate(codes, x, lo, out);
  while (out->gain < 255 && out->bits > budget) {
    evaluate(codes, x, out->gain + 1, out);
  }
  if (out->bits > budget || out->bits > 4095) {
    // Very low bitrate: keep the longest prefix of pairs that fits.
    int low = 0, high = out->big_values;
    Quantized best;
    best.table = 0;
    best.bits = 0;
    best.gain = out->gain;
    best.big_values = 0;
    for (int i = 0; i < 576; ++i) best.q[i] = 0;
    while (low <= high) {
      const int mid = (low + high) / 2;
      uint32_t bits = 0;
      uint8_t table = 0;
      if (choose_table(codes, out->q, static_cast<uint16_t>(mid), &table, &bits) && bits <= budget) {
        best.big_values = static_cast<uint16_t>(mid);
        best.table = table;
        best.bits = bits;
        low = mid + 1;
      } else {
        high = mid - 1;
      }
    }
    *out = best;
  }
}

void write_value(BitWriter* bw, int mag, bool negative, int linbits) {
  if (mag == 0) return;
  if (linbits && mag >= 15) bw->put(static_cast<uint32_t>(mag - 15), linbits);
  bw->put(negative ? 1u : 0u, 1);
}

void write_huffman(BitWriter* bw, const uint32_t* codes, const Quantized& g) {
  if (g.table == 0 || g.big_values == 0) return;
  const int table = g.table;
  const int lin = kLinBits[table];
  for (uint16_t i = 0; i < g.big_values; ++i) {
    const int v0 = g.q[2 * i], v1 = g.q[2 * i + 1];
    int a = v0 < 0 ? -v0 : v0, b = v1 < 0 ? -v1 : v1;
    const int ka = a > 15 ? 15 : a, kb = b > 15 ? 15 : b;
    const uint32_t entry = codes[table * 256 + ((ka << 4) | kb)];
    const int length = static_cast<int>(entry >> 24);
    bw->put(entry & 0xFFFFFFu, length);
    write_value(bw, a, v0 < 0, lin);
    write_value(bw, b, v1 < 0, lin);
  }
}

// ---- Analysis: polyphase filterbank (the transpose of synth_block) and forward MDCT ----
void analyse_block(const AudioData& audio, uint32_t channel, uint64_t block, const float* h, const float* norm, float* out) {
  const uint64_t frames = audio.frame_count();
  const uint32_t channels = audio.format().channels;
  const ArrayView<const int16_t> samples = audio.samples();
  for (int j = 0; j < 32; ++j) {
    const float* hj = h + j * kH;
    const double scale = norm[j] ? 1.0 / static_cast<double>(norm[j]) : 0.0;
    for (int slot = 0; slot < 18; ++slot) {
      const uint64_t m = block * 18 + static_cast<uint64_t>(slot);
      const uint64_t base = m * 32;
      double acc = 0;
      if (base < frames) {
        for (int t = 0; t < kH; ++t) {
          const uint64_t idx = base + static_cast<uint64_t>(t);
          if (idx >= frames) break;
          acc += static_cast<double>(samples[idx * channels + channel]) * static_cast<double>(hj[t]);
        }
      }
      out[j * 18 + slot] = static_cast<float>(acc * scale);
    }
  }
  // Undo the decoder's change_sign (it flips odd time samples of odd subbands).
  for (int b = 1; b < 32; b += 2)
    for (int i = 1; i < 18; i += 2) out[b * 18 + i] = -out[b * 18 + i];
}

void inverse_antialias(float* x) {
  for (int band = 0; band < 31; ++band) {
    float* cur = x + band * 18;
    float* next = cur + 18;
    for (int i = 0; i < 8; ++i) {
      const float u = next[i], d = cur[17 - i];
      next[i] = u * kAntialias0[i] + d * kAntialias1[i];
      cur[17 - i] = d * kAntialias0[i] - u * kAntialias1[i];
    }
  }
}

void forward_coefficients(const ForwardMdct& mdct, const float* current, const float* next, float* x) {
  for (int j = 0; j < 32; ++j) mdct.forward(current, j, current, next, x);
  inverse_antialias(x);
}

// ---- The frame writer ----
bool write_frame(ByteBuffer* out, const VersionInfo& ver, uint8_t rate_index, uint8_t br_index, uint32_t rate, uint32_t frames_per_frame,
                 bool mono, uint32_t nch, uint32_t num_gr, uint32_t pad, const uint8_t* maindata, uint32_t main_bytes,
                 const Quantized* gr) {
  const uint32_t side_bytes = ver.mpeg1 ? (mono ? 17u : 32u) : (mono ? 9u : 17u);
  const uint32_t payload_bytes = static_cast<uint32_t>(frames_per_frame) - 4 - side_bytes;
  if (main_bytes > payload_bytes) return false;
  uint8_t header[4];
  header[0] = 0xFF;
  header[1] = static_cast<uint8_t>(0xE0 | (ver.version_bits << 3) | (1u << 1) | 1u);  // Layer III, no CRC
  header[2] = static_cast<uint8_t>((br_index << 4) | (rate_index << 2) | (pad << 1));
  header[3] = static_cast<uint8_t>(mono ? 0xC0u : 0x00u);
  uint8_t side[40] = {};
  BitWriter sw{side, sizeof side, 0, true};
  if (ver.mpeg1) {
    sw.put(0, 9);                  // main_data_begin
    sw.put(0, mono ? 5 : 3);       // private bits
    for (uint32_t c = 0; c < nch; ++c) sw.put(0, 4);  // scfsi
    for (uint32_t g = 0; g < num_gr; ++g)
      for (uint32_t c = 0; c < nch; ++c) {
        const Quantized& q = gr[g * nch + c];
        sw.put(q.bits, 12);
        sw.put(q.big_values, 9);
        sw.put(q.gain, 8);
        sw.put(0, 4);  // scalefac_compress: no scalefactors
        sw.put(0, 1);  // window_switching_flag: long block
        const uint32_t tables = (static_cast<uint32_t>(q.table) << 10) | (static_cast<uint32_t>(q.table) << 5) | q.table;
        sw.put(tables, 15);
        sw.put(15, 4);  // region0_count
        sw.put(6, 3);   // region1_count
        sw.put(0, 1);   // preflag
        sw.put(0, 1);   // scalefac_scale
        sw.put(0, 1);   // count1_table
      }
  } else {
    sw.put(0, 8);                  // main_data_begin
    sw.put(0, mono ? 1 : 2);       // private bits
    for (uint32_t c = 0; c < nch; ++c) {
      const Quantized& q = gr[c];
      sw.put(q.bits, 12);
      sw.put(q.big_values, 9);
      sw.put(q.gain, 8);
      sw.put(0, 9);  // scalefac_compress
      sw.put(0, 1);  // window_switching_flag
      const uint32_t tables = (static_cast<uint32_t>(q.table) << 10) | (static_cast<uint32_t>(q.table) << 5) | q.table;
      sw.put(tables, 15);
      sw.put(15, 4);
      sw.put(6, 3);
      sw.put(0, 1);  // scalefac_scale
      sw.put(0, 1);  // count1_table
    }
  }
  if (!sw.ok || sw.bits != uint64_t{side_bytes} * 8) return false;
  if (!out->append(ConstByteView(header, 4)) || !out->append(ConstByteView(side, side_bytes))) return false;
  if (main_bytes && !out->append(ConstByteView(maindata, main_bytes))) return false;
  for (uint32_t i = main_bytes; i < payload_bytes; ++i)
    if (!out->put8(0)) return false;
  (void)rate;
  return true;
}

}  // namespace

bool encode_mp3(const AudioData& audio, uint32_t bitrate_bps, ByteBuffer* out) {
  if (!out) return false;
  out->clear();
  if (audio.empty()) return false;
  const audio::StreamFormat& f = audio.format();
  if (f.channels < 1 || f.channels > 2 || f.type != audio::SampleType::S16) return false;
  VersionInfo ver;
  if (!version_for_rate(f.sample_rate, &ver)) return false;  // (MP3 has only the nine standard sample rates)
  const bool mono = f.channels == 1;
  const uint32_t nch = f.channels;
  const uint32_t num_gr = ver.mpeg1 ? 2 : 1;
  const uint32_t samples_per_frame = num_gr * kGranuleSamples;
  const uint16_t* const rates = ver.mpeg1 ? kBitratesMpeg1 : kBitratesLsf;
  uint8_t br_index = 0;
  if (bitrate_bps) {
    if (bitrate_bps > static_cast<uint32_t>(rates[14]) * 1000u) return false;
    const uint32_t wanted = (bitrate_bps + 500) / 1000;
    uint32_t best_diff = 0xFFFFFFFFu;
    for (uint8_t i = 1; i < 15; ++i) {
      const uint32_t diff = wanted > rates[i] ? wanted - rates[i] : rates[i] - wanted;
      if (diff < best_diff) {
        best_diff = diff;
        br_index = i;
      }
    }
  } else {
    const uint32_t wanted = ver.mpeg1 ? (mono ? 64u : 128u) : (mono ? 32u : 64u);
    br_index = bitrate_index(wanted, ver.mpeg1);
  }
  if (br_index == 0) return false;
  const uint32_t kbps = bitrate_kbps(br_index, ver.mpeg1);
  const uint32_t kbps_hz = kbps * 1000;
  (void)kbps_hz;

  allocators::IAllocator& allocator = audio.allocator();
  ArrayView<float> h_view = allocate_view<float>(allocator, 32 * kH);
  ArrayView<float> norm_view = allocate_view<float>(allocator, 32);
  if (h_view.empty() || norm_view.empty()) {
    release_view(allocator, h_view);
    release_view(allocator, norm_view);
    return false;
  }
  ArrayView<uint32_t> codes = allocate_view<uint32_t>(allocator, 32 * 256);
  if (codes.empty()) {
    release_view(allocator, h_view);
    release_view(allocator, norm_view);
    return false;
  }
  const float* h = h_view.data();
  const float* norm = norm_view.data();
  {
    float* hd = h_view.data();
    for (int k = 0; k < 32; ++k) {
      float state[15 * 64] = {};
      float sb[576] = {};
      int16_t pcm[576];
      sb[k * 18] = kImpulse;
      mp3enc::synth_block(sb, pcm, state);
      double nk = 0;
      for (int t = 0; t < kH; ++t) {
        const float v = static_cast<float>(pcm[t]) / kImpulse;
        hd[k * kH + t] = v;
        nk += static_cast<double>(v) * v;
      }
      if (nk <= 0) {
        release_view(allocator, codes);
        release_view(allocator, h_view);
        release_view(allocator, norm_view);
        return false;
      }
      norm_view[k] = static_cast<float>(nk);
    }
  }
  mp3enc::build_huffman_codes(codes.data());

  ForwardMdct mdct;
  mdct.build();

  const uint64_t total_input = audio.frame_count();
  const uint64_t signal_blocks = (total_input + kGranuleSamples - 1) / kGranuleSamples;
  uint64_t total_blocks = signal_blocks + 1;  // (one zero block flushes the MDCT overlap and filterbank delay)
  const uint64_t total_frames = (total_blocks + num_gr - 1) / num_gr;
  total_blocks = total_frames * num_gr;
  const uint32_t side_bytes = ver.mpeg1 ? (mono ? 17u : 32u) : (mono ? 9u : 17u);

  // Subband blocks for both channels, kept as current and next so the forward MDCT has its lookahead.
  float s_cur[2][576] = {};
  float s_next[2][576] = {};
  for (uint32_t c = 0; c < nch; ++c) analyse_block(audio, c, 0, h, norm, s_cur[c]);

  uint64_t pad_acc = 0;
  bool ok = true;
  for (uint64_t frame = 0; frame < total_frames && ok; ++frame) {
    const uint64_t denom = static_cast<uint64_t>(f.sample_rate) * 8;
    const uint64_t numerator = static_cast<uint64_t>(samples_per_frame) * kbps_hz;
    const uint64_t base_bytes = numerator / denom;
    pad_acc += numerator % denom;
    const uint32_t pad = pad_acc >= denom ? 1u : 0u;
    if (pad_acc >= denom) pad_acc -= denom;
    const uint32_t frame_bytes = static_cast<uint32_t>(base_bytes + pad);
    const uint32_t payload_bytes = frame_bytes - 4 - side_bytes;
    if (payload_bytes == 0 || payload_bytes > 2304) {
      ok = false;
      break;
    }
    const uint32_t available_bits = payload_bytes * 8;
    const uint32_t share = available_bits / (num_gr * nch);
    uint8_t maindata[2304] = {};
    BitWriter bw{maindata, sizeof maindata, 0, true};
    Quantized gr[4];
    for (uint32_t g = 0; g < num_gr && ok; ++g) {
      const uint64_t block = frame * num_gr + g;
      for (uint32_t c = 0; c < nch; ++c) {
        for (uint32_t cc = 0; cc < nch; ++cc) {
          if (block + 1 < total_blocks) analyse_block(audio, cc, block + 1, h, norm, s_next[cc]);
          else for (int i = 0; i < 576; ++i) s_next[cc][i] = 0;
        }
        float x[576];
        forward_coefficients(mdct, s_cur[c], s_next[c], x);
        Quantized& q = gr[g * nch + c];
        choose_granule(codes.data(), x, share, &q);
        const uint64_t before = bw.bits;
        write_huffman(&bw, codes.data(), q);
        const uint64_t written = bw.bits - before;
        if (!bw.ok || written > 4095 || written > share) {
          ok = false;
          break;
        }
        q.bits = static_cast<uint32_t>(written);
        if (c + 1 == nch) {
          // Advance the lookahead for the next granule's forward MDCT.
          for (uint32_t cc = 0; cc < nch; ++cc)
            for (int i = 0; i < 576; ++i) {
              s_cur[cc][i] = s_next[cc][i];
            }
        }
      }
      if (!ok) break;
    }
    if (!ok) break;
    // For stereo the lookahead was advanced inside the channel loop after the second channel read it; for the next
    // granule both channels already hold their next block. (For the last granule of a frame too.)
    const uint32_t main_bytes = static_cast<uint32_t>((bw.bits + 7) / 8);
    if (!write_frame(out, ver, static_cast<uint8_t>(ver.rate_index), br_index, f.sample_rate, frame_bytes, mono, nch, num_gr, pad,
                     maindata, main_bytes, gr)) {
      ok = false;
      break;
    }
  }
  release_view(allocator, codes);
  release_view(allocator, h_view);
  release_view(allocator, norm_view);
  if (!ok) {
    out->clear();
    return false;
  }
  return true;
}

}  // namespace media
