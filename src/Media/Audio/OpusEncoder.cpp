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

// Ogg Opus encoder (RFC 6716, RFC 7845): 20 ms CELT-only frames, mono or stereo, always decoded at 48 kHz. The encoder uses the
// decoder's CELT tables and transform (OpusCelt.cpp, OpusCeltTables.inc) and the inverse of its range coder (OpusRange.hpp). A
// mono stream in a stereo OpusHead (the TOC mono bit) is valid Opus and decodes to the same signal on both channels. Not done:
// SILK and hybrid modes, transient/short blocks, stereo coupling (mid/side, intensity, dual stereo), postfilter, anti-collapse.
#include "Math/FloatMath.hpp"
#include "Media/Audio/OpusCelt.hpp"
#include "Media/AudioCodecs.hpp"
#include "Media/OggWriter.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/UniquePointer.hpp"

namespace media {
namespace opus {
namespace {

#include "Media/Audio/OpusCeltTables.inc"

constexpr int kLM = 3;
constexpr int kM = 8;
constexpr int kFrame = 960;
constexpr int kPreSkip = 120;
constexpr int kBitRes = 3;
constexpr int kMaxFineBits = 8;
constexpr int kFineOffset = 21;
constexpr int kQthetaOffset = 4;
constexpr int kLogMaxPseudo = 6;
constexpr int kAllocSteps = 6;
constexpr int kSpreadNormal = 2;
constexpr int kMaxBands = 21;
constexpr int kMaxBytes = 1275;
const uint8_t kSmallEnergyIcdf[3] = {2, 1, 0};

inline int imin(int a, int b) { return a < b ? a : b; }
inline int imax(int a, int b) { return a > b ? a : b; }
inline int32_t i32min(int32_t a, int32_t b) { return a < b ? a : b; }
inline int32_t i32max(int32_t a, int32_t b) { return a > b ? a : b; }
inline int16_t eband(int i) { return kCeltEBands[i]; }
inline int ilog(uint32_t v) {
  int r = 0;
  while (v) {
    ++r;
    v >>= 1;
  }
  return r;
}

float eMeans(int i) {
  static const float kMeans[25] = {6.437500f, 6.250000f, 5.750000f, 5.312500f, 5.062500f, 4.812500f, 4.500000f, 4.375000f, 4.875000f,
                                   4.687500f, 4.562500f, 4.437500f, 4.875000f, 4.625000f, 4.312500f, 4.500000f, 4.375000f, 4.625000f,
                                   4.750000f, 4.437500f, 3.750000f, 3.750000f, 3.750000f, 3.750000f, 3.750000f};
  return kMeans[i];
}

// log2(x) for x > 0: the exponent from the float bits and a short series for the mantissa in [1, 2).
float log2_approx(float x) {
  if (!(x > 0)) return -60.f;
  int e = 0;
  while (x >= 2.f) {
    x *= 0.5f;
    ++e;
  }
  while (x < 1.f) {
    x *= 2.f;
    --e;
  }
  const float z = (x - 1.f) / (x + 1.f), z2 = z * z;
  float sum = 0.f, term = z;
  for (int i = 0; i < 7; i++) {
    sum += term / static_cast<float>(2 * i + 1);
    term *= z2;
  }
  return static_cast<float>(e) + 2.91124f * sum;   // 2 / ln(2)
}

float exp2_approx(float x) {
  if (x < -60.f) return 0.f;
  if (x > 60.f) x = 60.f;
  int e = static_cast<int>(x >= 0 ? x : x - 1.f);
  const float f = x - static_cast<float>(e);
  float p = 1.f, term = 1.f;
  for (int i = 1; i <= 7; i++) {
    term *= f * 0.69314718f / static_cast<float>(i);
    p += term;
  }
  if (e >= 0)
    for (int i = 0; i < e; i++) p *= 2.f;
  else
    for (int i = 0; i < -e; i++) p *= 0.5f;
  return p;
}

inline int get_pulses(int i) { return i < 8 ? i : (8 + (i & 7)) << ((i >> 3) - 1); }
inline const uint8_t* cache_for(int band, int lm) { return kCeltCacheBits + kCeltCacheIndex[(lm + 1) * kMaxBands + band]; }
int bits2pulses(int band, int lm, int bits) {
  const uint8_t* cache = cache_for(band, lm);
  int lo = 0, hi = cache[0];
  bits--;
  for (int i = 0; i < kLogMaxPseudo; ++i) {
    const int mid = (lo + hi + 1) >> 1;
    if (static_cast<int>(cache[mid]) >= bits) hi = mid;
    else lo = mid;
  }
  if (bits - (lo == 0 ? -1 : static_cast<int>(cache[lo])) <= static_cast<int>(cache[hi]) - bits) return lo;
  return hi;
}
int pulses2bits(int band, int lm, int pulses) { return pulses == 0 ? 0 : cache_for(band, lm)[pulses] + 1; }

inline int frac_mul16(int a, int b) { return (16384 + (static_cast<int16_t>(a) * static_cast<int16_t>(b))) >> 15; }
int bitexact_cos(int x16) {
  const int32_t tmp = (4096 + (static_cast<int32_t>(static_cast<int16_t>(x16)) * static_cast<int16_t>(x16))) >> 13;
  int x2 = static_cast<int16_t>(tmp);
  x2 = (32767 - x2) + frac_mul16(x2, (-7651 + frac_mul16(x2, (8277 + frac_mul16(-626, x2)))));
  return 1 + x2;
}
int bitexact_log2tan(int isin, int icos) {
  const int lc = ilog(static_cast<uint32_t>(icos));
  const int ls = ilog(static_cast<uint32_t>(isin));
  icos <<= 15 - lc;
  isin <<= 15 - ls;
  return (ls - lc) * (1 << 11) + frac_mul16(isin, frac_mul16(isin, -2597) + 7932) - frac_mul16(icos, frac_mul16(icos, -2597) + 7932);
}
int compute_qn(int N, int b, int offset, int pulse_cap) {
  static const int16_t exp2_table8[8] = {16384, 17866, 19483, 21247, 23170, 25267, 27554, 30048};
  const int N2 = 2 * N - 1;
  int qb = (b + N2 * offset) / N2;
  qb = imin(b - pulse_cap - (4 << kBitRes), qb);
  qb = imin(8 << kBitRes, qb);
  if (qb < (1 << kBitRes >> 1)) return 1;
  int qn = exp2_table8[qb & 0x7] >> (14 - (qb >> kBitRes));
  return (qn + 1) >> 1 << 1;
}

// ---- range encoder: the inverse of RangeDecoder (RFC 6716 section 4.1) --------------------------------------------------------
class Enc {
 public:
  explicit Enc(int capacity) : capacity_(capacity > kMaxBytes ? kMaxBytes : capacity) {}
  uint32_t low = 0, rng = 1u << 31;
  int nbits = 33;
  int range_len = 0, raw_len = 0, raw_bits = 0;
  bool ok = true;

  void encode(unsigned fl, unsigned fh, unsigned ft) {
    if (ft == 0 || fh <= fl || fh > ft) {
      ok = false;
      return;
    }
    const uint32_t ext = rng / ft;
    if (fl > 0) {
      low += rng - ext * (ft - fl);
      rng = ext * (fh - fl);
    } else {
      rng = rng - ext * (ft - fh);
    }
    normalize();
  }
  void bit_logp(unsigned logp, int bit) {
    const uint32_t s = rng >> logp;
    if (bit) {
      low += rng - s;
      rng = s;
    } else {
      rng -= s;
    }
    normalize();
  }
  void icdf(const uint8_t* table, unsigned ftb, int sym) {
    const uint32_t r = rng >> ftb;
    if (sym == 0) {
      rng = rng - r * table[0];
    } else {
      low += rng - r * table[sym - 1];
      rng = r * (table[sym - 1] - table[sym]);
    }
    normalize();
  }
  void bits(unsigned n, uint32_t v) {
    for (unsigned i = 0; i < n; i++) {
      if ((raw_bits & 7) == 0) {
        if (raw_len >= kMaxBytes || range_len + raw_len > capacity_) {
          ok = false;
          return;
        }
        raw_[raw_len++] = 0;
      }
      if ((v >> i) & 1) raw_[raw_len - 1] |= static_cast<uint8_t>(1u << (raw_bits & 7));
      ++raw_bits;
    }
    nbits += static_cast<int>(n);
  }
  void uint_(uint32_t ft, uint32_t v) {
    if (ft == 0) {
      ok = false;
      return;
    }
    ft--;
    int ftb = ilog(ft);
    if (ftb > 8) {
      ftb -= 8;
      const unsigned top = (ft >> ftb) + 1;
      const unsigned s = v >> ftb;
      encode(s, s + 1, top);
      bits(static_cast<unsigned>(ftb), v & ((1u << ftb) - 1));
    } else {
      encode(v, v + 1, ft + 1);
    }
  }
  int tell() const { return nbits - ilog(rng); }
  uint32_t tell_frac() const {
    static const unsigned correction[8] = {35733, 38967, 42495, 46340, 50535, 55109, 60097, 65535};
    const uint32_t nb = static_cast<uint32_t>(nbits) << 3;
    int l = ilog(rng);
    const uint32_t r = rng >> (l - 16);
    unsigned b = (r >> 12) - 8;
    b += r > correction[b];
    l = (l << 3) + static_cast<int>(b);
    return nb - static_cast<uint32_t>(l);
  }
  bool finish() {
    // Any value in [low, low + rng) decodes the same symbols: round low up to a multiple of 2^15 so the last two
    // termination bytes are zero and can be left to the zero padding (saving room at the end of the packet).
    const uint32_t rounded = (low + 0x7FFFFFu) & ~uint32_t{0x7FFFFFu};
    if (rounded >= low && rounded - low < rng) low = rounded;
    carry();
    uint8_t tail[4];
    for (int i = 0; i < 4; i++) {
      tail[i] = static_cast<uint8_t>(low >> 23);
      low = (low & 0x7FFFFFu) << 8;
    }
    int tail_len = 4;
    while (tail_len > 0 && tail[tail_len - 1] == 0) tail_len--;
    if (range_len + tail_len > kMaxBytes) {
      ok = false;
      return false;
    }
    for (int i = 0; i < tail_len; i++) out_[range_len + i] = tail[i];
    range_len += tail_len;
    return ok;
  }
  // Writes the frame of `len` bytes: the range bytes, zero padding, then the raw bits at the end (reversed bytes).
  bool write_to(uint8_t* dst, int len) {
    if (!finish()) return false;
    if (range_len + raw_len > len) return false;
    for (int i = 0; i < range_len; i++) dst[i] = out_[i];
    for (int i = range_len; i < len - raw_len; i++) dst[i] = 0;
    for (int i = 0; i < raw_len; i++) dst[len - 1 - i] = raw_[i];
    return ok;
  }

 private:
  void carry() {
    if (low >= (1u << 31)) {
      low &= (1u << 31) - 1;
      for (int i = range_len - 1; i >= 0; i--) {
        const unsigned v = static_cast<unsigned>(out_[i]) + 1;
        out_[i] = static_cast<uint8_t>(v);
        if (v <= 255) break;
      }
    }
  }
  void normalize() {
    carry();
    while (rng <= (1u << 23)) {
      if (range_len >= kMaxBytes) {
        ok = false;
        return;
      }
      out_[range_len++] = static_cast<uint8_t>(low >> 23);
      low = (low & 0x7FFFFFu) << 8;
      rng <<= 8;
      nbits += 8;
    }
  }
  int capacity_;
  uint8_t out_[kMaxBytes] = {};
  uint8_t raw_[kMaxBytes] = {};
};

// ---- PVQ ranking, spreading rotation and the forward partition encoder --------------------------------------------------------
void unext(uint32_t* ui, unsigned len, uint32_t ui0) {
  unsigned j = 1;
  do {
    const uint32_t ui1 = ui[j] + ui[j - 1] + ui0;
    ui[j - 1] = ui0;
    ui0 = ui1;
  } while (++j < len);
  ui[j - 1] = ui0;
}
void uprev(uint32_t* ui, unsigned n, uint32_t ui0) {
  unsigned j = 1;
  do {
    const uint32_t ui1 = ui[j] - ui[j - 1] - ui0;
    ui[j - 1] = ui0;
    ui0 = ui1;
  } while (++j < n);
  ui[j - 1] = ui0;
}
uint32_t ncwrs_urow(unsigned n, unsigned k, uint32_t* u) {
  const unsigned len = k + 2;
  u[0] = 0;
  u[1] = 1;
  for (unsigned i = 2; i < len; ++i) u[i] = (i << 1) - 1;
  for (unsigned i = 2; i < n; i++) unext(u + 1, k + 1, 1);
  return u[k] + u[k + 1];
}
// Rank of pulse vector y: the inverse of cwrsi (OpusCelt.cpp).
uint32_t icwrs(int n, int k, const int* y, int* ks, uint32_t* high, uint32_t* low, uint32_t* u) {
  const uint32_t nc = ncwrs_urow(static_cast<unsigned>(n), static_cast<unsigned>(k), u);
  int kj = k;
  for (int j = 0; j < n; j++) {
    const int aj = y[j] < 0 ? -y[j] : y[j];
    if (aj > kj) return nc;
    const int kn = kj - aj;
    high[j] = u[kj + 1];
    low[j] = u[kn];
    ks[j + 1] = kn;
    uprev(u, static_cast<unsigned>(kn) + 2, 0);
    kj = kn;
  }
  if (kj != 0) return nc;
  uint32_t idx = 0;
  for (int j = n - 1; j >= 0; j--) {
    const uint32_t i1 = idx + low[j];
    idx = y[j] < 0 ? i1 + high[j] : i1;
  }
  return idx;
}
void exp_rotation1(float* X, int len, int stride, float c, float s) {
  const float ms = -s;
  float* Xptr = X;
  for (int i = 0; i < len - stride; i++) {
    const float x1 = Xptr[0], x2 = Xptr[stride];
    Xptr[stride] = c * x2 + s * x1;
    *Xptr++ = c * x1 + ms * x2;
  }
  Xptr = &X[len - 2 * stride - 1];
  for (int i = len - 2 * stride - 1; i >= 0; i--) {
    const float x1 = Xptr[0], x2 = Xptr[stride];
    Xptr[stride] = c * x2 + s * x1;
    *Xptr-- = c * x1 + ms * x2;
  }
}
void exp_rotation(float* X, int len, int dir, int stride, int K, int spread) {
  static const int kSpreadFactor[3] = {15, 10, 5};
  if (2 * K >= len || spread == 0) return;
  const int factor = kSpreadFactor[spread - 1];
  const float gain = static_cast<float>(len) / static_cast<float>(len + factor * K);
  const float theta = .5f * gain * gain;
  const float c = static_cast<float>(fmath::cos((.5f * 3.141592653f) * theta));
  const float s = static_cast<float>(fmath::cos((.5f * 3.141592653f) * (1.f - theta)));
  int stride2 = 0;
  if (len >= 8 * stride) {
    stride2 = 1;
    while ((stride2 * stride2 + stride2) * stride + (stride >> 2) < len) stride2++;
  }
  len = len / stride;
  for (int i = 0; i < stride; i++) {
    if (dir < 0) {
      if (stride2) exp_rotation1(X + i * len, len, stride2, s, c);
      exp_rotation1(X + i * len, len, 1, c, s);
    } else {
      exp_rotation1(X + i * len, len, 1, c, -s);
      if (stride2) exp_rotation1(X + i * len, len, stride2, s, -c);
    }
  }
}

void encode_pvq(Enc& ec, const float* target, int N, int K, int spread, float* scratch, uint32_t* uwork, int* iwork, uint32_t* hwork,
                uint32_t* lwork, int* kwork) {
  if (K <= 0) return;
  for (int i = 0; i < N; i++) scratch[i] = target[i];
  exp_rotation(scratch, N, +1, 1, K, spread);
  for (int i = 0; i < N; i++) iwork[i] = 0;
  float sum = 0.f;
  for (int i = 0; i < N; i++) sum += scratch[i] < 0 ? -scratch[i] : scratch[i];
  if (!(sum > 1e-20f)) {
    // A silent vector still needs a valid pulse vector: all pulses on the first coordinate.
    for (int k = 0; k < K; k++) iwork[0]++;
  } else {
    for (int k = 0; k < K; k++) {
      int best = 0;
      float best_score = -1.f;
      for (int j = 0; j < N; j++) {
        const float a = scratch[j] < 0 ? -scratch[j] : scratch[j];
        const int c = iwork[j] < 0 ? -iwork[j] : iwork[j];
        const float score = a / static_cast<float>(c + 1);
        if (score > best_score) {
          best_score = score;
          best = j;
        }
      }
      iwork[best] += scratch[best] < 0 ? -1 : 1;
    }
  }
  const uint32_t nc = ncwrs_urow(static_cast<unsigned>(N), static_cast<unsigned>(K), uwork);
  const uint32_t rank = icwrs(N, K, iwork, kwork, hwork, lwork, uwork);
  ec.uint_(nc, rank);
}

struct BoolCtx {
  Enc* ec;
  int i;
  int remaining_bits;
  int spread;
};

void compute_theta_enc(BoolCtx& ctx, const float* target, int N, int* b, int lm, int* itheta_out, int* delta_out, int* qalloc_out) {
  Enc& ec = *ctx.ec;
  const int pulse_cap = kCeltLogN[ctx.i] + lm * (1 << kBitRes);
  const int offset = (pulse_cap >> 1) - kQthetaOffset;
  const int qn = compute_qn(N, *b, offset, pulse_cap);
  const int32_t tell = static_cast<int32_t>(ec.tell_frac());
  int itheta = 0;
  if (qn != 1) {
    float e0 = 0.f, e1 = 0.f;
    for (int j = 0; j < N; j++) {
      e0 += target[j] * target[j];
      e1 += target[N + j] * target[N + j];
    }
    const float desired = (e0 + e1) > 1e-20f ? static_cast<float>(fmath::sqrt(static_cast<double>(e0 / (e0 + e1)))) : 0.70710678f;
    int best = 0;
    float best_diff = 2.f;
    for (int idx = 0; idx <= qn; idx++) {
      const int th = static_cast<int>(static_cast<int32_t>(idx) * 16384 / qn);
      const float m = static_cast<float>(bitexact_cos(th)) * (1.f / 32768.f);
      const float diff = m > desired ? m - desired : desired - m;
      if (diff < best_diff) {
        best_diff = diff;
        best = idx;
      }
    }
    const int half = qn >> 1;
    int fl, fs;
    const int ft = ((half + 1) * (half + 1));
    if (best <= half) {
      fl = best * (best + 1) / 2;
      fs = best + 1;
    } else {
      fs = qn + 1 - best;
      fl = ft - ((qn + 1 - best) * (qn + 2 - best) >> 1);
    }
    if (fl < 0) fl = 0;
    if (fl + fs > ft) fs = ft - fl;
    ec.encode(static_cast<unsigned>(fl), static_cast<unsigned>(fl + fs), static_cast<unsigned>(ft));
    itheta = static_cast<int>(static_cast<int32_t>(best) * 16384 / qn);
  }
  const int qalloc = static_cast<int>(ec.tell_frac() - static_cast<uint32_t>(tell));
  *b -= qalloc;
  int delta;
  if (itheta == 0) {
    delta = -16384;
  } else if (itheta == 16384) {
    delta = 16384;
  } else {
    const int imid = bitexact_cos(itheta), iside = bitexact_cos(16384 - itheta);
    delta = frac_mul16((N - 1) << 7, bitexact_log2tan(iside, imid));
  }
  *itheta_out = itheta;
  *delta_out = delta;
  *qalloc_out = qalloc;
}

void partition_enc(BoolCtx& ctx, const float* target, int N, int b, int B, int lm, float* vq, uint32_t* uwork, int* iwork,
                   uint32_t* hwork, uint32_t* lwork, int* kwork) {
  Enc& ec = *ctx.ec;
  const int i = ctx.i;
  const uint8_t* cache = cache_for(i, lm);
  if (lm != -1 && b > cache[cache[0]] + 12 && N > 2) {
    N >>= 1;
    lm -= 1;
    B = (B + 1) >> 1;
    int itheta = 0, delta = 0, qalloc = 0;
    compute_theta_enc(ctx, target, N, &b, lm, &itheta, &delta, &qalloc);
    const int imid = itheta == 0 ? 32767 : (itheta == 16384 ? 0 : bitexact_cos(itheta));
    const int iside = itheta == 0 ? 0 : (itheta == 16384 ? 32767 : bitexact_cos(16384 - itheta));
    (void)imid;
    (void)iside;
    int mbits = imax(0, imin(b, (b - delta) / 2));
    int sbits = b - mbits;
    ctx.remaining_bits -= qalloc;
    const int32_t rebalance0 = ctx.remaining_bits;
    if (mbits >= sbits) {
      partition_enc(ctx, target, N, mbits, B, lm, vq, uwork, iwork, hwork, lwork, kwork);
      int32_t rebalance = mbits - (rebalance0 - ctx.remaining_bits);
      if (rebalance > 3 << kBitRes && itheta != 0) sbits += rebalance - (3 << kBitRes);
      partition_enc(ctx, target + N, N, sbits, B, lm, vq, uwork, iwork, hwork, lwork, kwork);
    } else {
      partition_enc(ctx, target + N, N, sbits, B, lm, vq, uwork, iwork, hwork, lwork, kwork);
      int32_t rebalance = sbits - (rebalance0 - ctx.remaining_bits);
      if (rebalance > 3 << kBitRes && itheta != 16384) mbits += rebalance - (3 << kBitRes);
      partition_enc(ctx, target, N, mbits, B, lm, vq, uwork, iwork, hwork, lwork, kwork);
    }
    return;
  }
  int q = bits2pulses(i, lm, b);
  int curr_bits = pulses2bits(i, lm, q);
  ctx.remaining_bits -= curr_bits;
  while (ctx.remaining_bits < 0 && q > 0) {
    ctx.remaining_bits += curr_bits;
    q--;
    curr_bits = pulses2bits(i, lm, q);
    ctx.remaining_bits -= curr_bits;
  }
  if (q != 0) {
    const int K = get_pulses(q);
    encode_pvq(ec, target, N, K, ctx.spread, vq, uwork, iwork, hwork, lwork, kwork);
  }
}

// ---- bit allocation (rate.c) for a single channel -----------------------------------------------------------------------------
struct Allocation {
  int pulses[kMaxBands] = {};
  int ebits[kMaxBands] = {};
  int fine_priority[kMaxBands] = {};
  int balance = 0;
};
int interp_bits2pulses_enc(int start, int end, int skip_start, const int* bits1, const int* bits2, const int* thresh, const int* cap,
                           int32_t total, int32_t* balance_out, int skip_rsv, int* pulses, int* ebits, int* fine_priority, int lm,
                           Enc& ec) {
  const int alloc_floor = 1 << kBitRes;
  const int stereo = 0;
  const int logM = lm << kBitRes;
  int lo = 0, hi = 1 << kAllocSteps;
  for (int i = 0; i < kAllocSteps; i++) {
    const int mid = (lo + hi) >> 1;
    int32_t psum = 0;
    int done = 0;
    for (int j = end; j-- > start;) {
      const int tmp = bits1[j] + (mid * static_cast<int32_t>(bits2[j]) >> kAllocSteps);
      if (tmp >= thresh[j] || done) {
        done = 1;
        psum += imin(tmp, cap[j]);
      } else if (tmp >= alloc_floor) {
        psum += alloc_floor;
      }
    }
    if (psum > total) hi = mid;
    else lo = mid;
  }
  int bits[kMaxBands] = {};
  int32_t psum = 0;
  int done = 0;
  for (int j = end; j-- > start;) {
    int tmp = bits1[j] + (static_cast<int32_t>(lo) * bits2[j] >> kAllocSteps);
    if (tmp < thresh[j] && !done) {
      tmp = tmp >= alloc_floor ? alloc_floor : 0;
    } else {
      done = 1;
    }
    tmp = imin(tmp, cap[j]);
    bits[j] = tmp;
    psum += tmp;
  }
  int codedBands;
  for (codedBands = end;; codedBands--) {
    const int j = codedBands - 1;
    if (j <= skip_start) {
      total += skip_rsv;
      break;
    }
    int32_t left = total - psum;
    const int32_t percoeff = left / (eband(codedBands) - eband(start));
    left -= (eband(codedBands) - eband(start)) * percoeff;
    const int rem = imax(left - (eband(j) - eband(start)), 0);
    const int band_width = eband(codedBands) - eband(j);
    int band_bits = static_cast<int>(bits[j] + percoeff * band_width + rem);
    if (band_bits >= imax(thresh[j], alloc_floor + (1 << kBitRes))) {
      ec.bit_logp(1, 1);   // (keep every band: bit 1 ends the drop loop)
      break;
    }
    psum -= bits[j];
    if (band_bits >= alloc_floor) {
      psum += alloc_floor;
      bits[j] = alloc_floor;
    } else {
      bits[j] = 0;
    }
  }
  int32_t left = total - psum;
  const int32_t percoeff = left / (eband(codedBands) - eband(start));
  left -= (eband(codedBands) - eband(start)) * percoeff;
  for (int j = start; j < codedBands; j++) bits[j] += static_cast<int>(percoeff * (eband(j + 1) - eband(j)));
  for (int j = start; j < codedBands; j++) {
    const int tmp = static_cast<int>(i32min(left, eband(j + 1) - eband(j)));
    bits[j] += tmp;
    left -= tmp;
  }
  int32_t balance = 0;
  int j;
  for (j = start; j < codedBands; j++) {
    const int N0 = eband(j + 1) - eband(j);
    const int N = N0 << lm;
    const int32_t bit = static_cast<int32_t>(bits[j]) + balance;
    int32_t excess;
    if (N > 1) {
      excess = i32max(bit - cap[j], 0);
      bits[j] = static_cast<int>(bit - excess);
      const int den = N;
      const int NClogN = den * (kCeltLogN[j] + logM);
      int offset = (NClogN >> 1) - den * kFineOffset;
      if (N == 2) offset += den << kBitRes >> 2;
      if (bits[j] + offset < den * 2 << kBitRes) offset += NClogN >> 2;
      else if (bits[j] + offset < den * 3 << kBitRes) offset += NClogN >> 3;
      ebits[j] = imax(0, bits[j] + offset + (den << (kBitRes - 1)));
      ebits[j] = ebits[j] / den >> kBitRes;
      if (ebits[j] > (bits[j] >> kBitRes)) ebits[j] = bits[j] >> stereo >> kBitRes;
      ebits[j] = imin(ebits[j], kMaxFineBits);
      fine_priority[j] = ebits[j] * (den << kBitRes) >= bits[j] + offset;
      bits[j] -= ebits[j] << kBitRes;
    } else {
      excess = i32max(0, bit - (1 << kBitRes));
      bits[j] = static_cast<int>(bit - excess);
      ebits[j] = 0;
      fine_priority[j] = 1;
    }
    if (excess > 0) {
      const int extra_fine = imin(static_cast<int>(excess >> (stereo + kBitRes)), kMaxFineBits - ebits[j]);
      ebits[j] += extra_fine;
      const int extra_bits = extra_fine << kBitRes;
      fine_priority[j] = extra_bits >= excess - balance;
      excess -= extra_bits;
    }
    balance = excess;
  }
  *balance_out = balance;
  for (; j < end; j++) {
    ebits[j] = bits[j] >> stereo >> kBitRes;
    bits[j] = 0;
    fine_priority[j] = ebits[j] < 1;
  }
  for (j = start; j < end; j++) {
    pulses[j] = bits[j];
    ebits[j] = ebits[j];
  }
  return codedBands;
}
int compute_allocation_enc(int start, int end, const int* offsets, const int* cap, int alloc_trim, int32_t total, int32_t* balance,
                           int* pulses, int* ebits, int* fine_priority, int lm, Enc& ec) {
  total = i32max(total, 0);
  int skip_start = start;
  const int skip_rsv = total >= 1 << kBitRes ? 1 << kBitRes : 0;
  total -= skip_rsv;
  int bits1[kMaxBands] = {}, bits2[kMaxBands] = {}, thresh[kMaxBands] = {}, trim_offset[kMaxBands] = {};
  for (int j = start; j < end; j++) {
    thresh[j] = imax(1 << kBitRes, (3 * (eband(j + 1) - eband(j)) << lm << kBitRes) >> 4);
    trim_offset[j] = (eband(j + 1) - eband(j)) * (alloc_trim - 5 - lm) * (end - j - 1) * (1 << (lm + kBitRes)) >> 6;
    if ((eband(j + 1) - eband(j)) << lm == 1) trim_offset[j] -= 1 << kBitRes;
  }
  int lo = 1, hi = 11 - 1;
  do {
    int done = 0, psum = 0;
    const int mid = (lo + hi) >> 1;
    for (int j = end; j-- > start;) {
      const int N = eband(j + 1) - eband(j);
      int bitsj = N * kCeltBandAllocation[mid * kMaxBands + j] << lm >> 2;
      if (bitsj > 0) bitsj = imax(0, bitsj + trim_offset[j]);
      bitsj += offsets[j];
      if (bitsj >= thresh[j] || done) {
        done = 1;
        psum += imin(bitsj, cap[j]);
      } else if (bitsj >= 1 << kBitRes) {
        psum += 1 << kBitRes;
      }
    }
    if (psum > total) hi = mid - 1;
    else lo = mid + 1;
  } while (lo <= hi);
  hi = lo--;
  for (int j = start; j < end; j++) {
    const int N = eband(j + 1) - eband(j);
    int bits1j = N * kCeltBandAllocation[lo * kMaxBands + j] << lm >> 2;
    int bits2j = hi >= 11 ? cap[j] : N * kCeltBandAllocation[hi * kMaxBands + j] << lm >> 2;
    if (bits1j > 0) bits1j = imax(0, bits1j + trim_offset[j]);
    if (bits2j > 0) bits2j = imax(0, bits2j + trim_offset[j]);
    if (lo > 0) bits1j += offsets[j];
    bits2j += offsets[j];
    if (offsets[j] > 0) skip_start = j;
    bits2j = imax(0, bits2j - bits1j);
    bits1[j] = bits1j;
    bits2[j] = bits2j;
  }
  return interp_bits2pulses_enc(start, end, skip_start, bits1, bits2, thresh, cap, total, balance, skip_rsv, pulses, ebits,
                                fine_priority, lm, ec);
}
void init_caps(int* cap, int lm) {
  for (int i = 0; i < kMaxBands; i++) {
    const int N = (eband(i + 1) - eband(i)) << lm;
    cap[i] = (kCeltCacheCaps[kMaxBands * (2 * lm + 0) + i] + 64) * N >> 2;
  }
}

// The energy coder's Laplace distribution, inverted analytically: the 15-bit symbol interval [fl, fh) that decodes to `target`.
bool laplace_interval(unsigned fs0, int decay, int target, unsigned* fl_out, unsigned* fh_out) {
  if (target == 0) {
    *fl_out = 0;
    *fh_out = fs0 < 32768 ? fs0 : 32768;
    return true;
  }
  const unsigned want = static_cast<unsigned>(target < 0 ? -target : target);
  if (want == 0) return false;
  unsigned cur = 1;
  unsigned fl = fs0;
  unsigned fs = static_cast<unsigned>((32768 - 1 * (2 * 16) - fs0) * static_cast<uint32_t>(16384 - decay) >> 15) + 1;
  while (fs > 1) {
    if (cur == want) {
      if (target > 0) {
        *fl_out = fl + fs;
        *fh_out = fl + 2 * fs;
      } else {
        *fl_out = fl;
        *fh_out = fl + fs;
      }
      return *fl_out < 32768;
    }
    const unsigned doubled = fs * 2;
    fl += doubled;
    fs = static_cast<unsigned>(((doubled - 2) * static_cast<uint32_t>(decay)) >> 15) + 1;
    cur++;
  }
  // fs == 1: each further magnitude takes two symbols; the first is negative, the second positive.
  if (want < cur) return false;
  const unsigned di = want - cur;
  const unsigned at = fl + 2 * di;
  if (target > 0)
    *fl_out = at + 1;
  else
    *fl_out = at;
  *fh_out = *fl_out + 1;
  if (*fl_out >= 32768) return false;
  if (*fh_out > 32768) *fh_out = 32768;
  return true;
}

// ---- one frame ----------------------------------------------------------------------------------------------------------------
struct FrameWork {
  float W[kFrame], H[kFrame], T[800], S[kFrame], SB[kFrame];
  float trans[2048], vq[256];
  uint32_t u[300], high[256], low[256];
  int iy[256], ks[257];
  uint8_t data[kMaxBytes];
};

bool encode_frame_celt(const AudioData& audio, uint64_t n48, uint64_t frame_index, int target_len, FrameWork* w, uint8_t* dst, int* out_len) {
  const uint32_t rate = audio.format().sample_rate;
  const uint32_t channels = audio.format().channels;
  const uint64_t frames_in = audio.frame_count();
  const ArrayView<int16_t> samples = audio.samples();
  const float coef = 0.85000610f;
  // The target PCM (in 16-bit units) at a 48 kHz position, resampled linearly, or 0 outside the sound.
  auto pcm_at = [&](int64_t pos) -> float {
    if (pos < 0 || static_cast<uint64_t>(pos) >= n48) return 0.f;
    if (rate == 48000) {
      int32_t v = samples[static_cast<uint64_t>(pos) * channels];
      if (channels == 2) v = (v + samples[static_cast<uint64_t>(pos) * 2 + 1]) / 2;
      return static_cast<float>(v);
    }
    const uint64_t num = static_cast<uint64_t>(pos) * rate;
    const uint64_t i0 = num / 48000, frac = num % 48000;
    const uint64_t i1 = i0 + 1 < frames_in ? i0 + 1 : i0;
    auto mix = [&](uint64_t idx) -> int32_t {
      int32_t v = samples[idx * channels];
      if (channels == 2) v = (v + samples[idx * 2 + 1]) / 2;
      return v;
    };
    const int64_t v = static_cast<int64_t>(mix(i0)) * static_cast<int64_t>(48000 - frac) + static_cast<int64_t>(mix(i1)) * static_cast<int64_t>(frac);
    return static_cast<float>(v / 48000);
  };
  const int64_t base = static_cast<int64_t>(frame_index) * kFrame;
  auto tmp_at = [&](int64_t pos) -> float { return pcm_at(pos - kPreSkip); };
  auto synth_at = [&](int64_t pos) -> float { return tmp_at(pos) - coef * tmp_at(pos - 1); };
  for (int k = 0; k < kFrame; k++) w->S[k] = synth_at(base + k);
  for (int k = 0; k < 120; k++) w->SB[k] = synth_at(base + kFrame + k);

  // Analysis window/overlap, inverse of the decoder's synthesis window rotation.
  float win[120];
  for (int i = 0; i < 120; i++) {
    const float s = static_cast<float>(fmath::sin(1.5707963267948966 * (i + 0.5) / 120.0));
    win[i] = static_cast<float>(fmath::sin(1.5707963267948966 * s * s));
  }
  for (int i = 0; i < 60; i++) w->W[59 - i] = -win[i] * w->S[i] + win[119 - i] * w->S[119 - i];
  for (int j = 60; j < 900; j++) w->W[j] = w->S[j + 60];
  for (int i = 0; i < 60; i++) w->W[900 + i] = win[119 - i] * w->SB[i] + win[i] * w->SB[119 - i];

  // Forward MDCT of the folded time block W (the inverse of the decoder's synthesis transform).
  CeltDecoder transform;
  transform.forward_mdct(w->W, w->H, w->trans);
  for (int i = 800; i < kFrame; i++) w->H[i] = 0.f;

  // Target band energies (log2 gain, with the mean removed as the decoder adds it back).
  float target_e[kMaxBands] = {};
  for (int i = 0; i < kMaxBands; i++) {
    const int a = kM * eband(i), b = kM * eband(i + 1);
    float e = 0.f;
    for (int k = a; k < b; k++) e += w->H[k] * w->H[k];
    target_e[i] = 0.5f * log2_approx(e + 1e-12f) - eMeans(i);
  }

  const int len = target_len;
  Enc enc(len);
  // Silence flag (0), postfilter off, no transient, intra energy.
  enc.bit_logp(15, 0);
  const int32_t total_bits0 = len * 8;
  enc.bit_logp(1, 0);      // postfilter off
  enc.bit_logp(3, 0);      // long block
  enc.bit_logp(3, 1);      // intra energy
  // Coarse energy (intra predictor).
  float prev = 0.f;
  float coarse[kMaxBands] = {};
  const int beta = 4915;
  const float beta_f = static_cast<float>(beta) / 32768.f;
  const uint8_t* prob_model = kCeltEProbModel + kLM * 84 + 1 * 42;
  for (int i = 0; i < kMaxBands; i++) {
    int target_q = static_cast<int>(target_e[i] - prev >= 0 ? target_e[i] - prev + 0.5f : target_e[i] - prev - 0.5f);
    const int32_t budget = len * 8;
    int q;
    if (budget - enc.tell() >= 15) {
      unsigned fl = 0, fh = 0;
      const unsigned fs = static_cast<unsigned>(prob_model[2 * imin(i, 20)]) << 7;
      const int decay = static_cast<int>(prob_model[2 * imin(i, 20) + 1]) << 6;
      if (!laplace_interval(fs, decay, target_q, &fl, &fh)) {
        // Outside the distribution's reach: use the nearest value it can code.
        target_q = target_q < 0 ? -40 : 40;
        if (!laplace_interval(fs, decay, target_q, &fl, &fh)) return false;
      }
      enc.encode(fl, fh, 32768);
      q = target_q;
    } else if (budget - enc.tell() >= 2) {
      int sym = target_q < -1 ? 1 : target_q == 0 ? 0 : target_q == 1 ? 2 : target_q < -1 ? 1 : 1;
      enc.icdf(kSmallEnergyIcdf, 2, sym);
      q = sym == 0 ? 0 : (sym == 1 ? -1 : 1);
    } else if (budget - enc.tell() >= 1) {
      const int bit = target_q < 0 ? 1 : 0;
      enc.bit_logp(1, bit);
      q = bit ? -1 : 0;
    } else {
      q = -1;
    }
    coarse[i] = prev + static_cast<float>(q);
    prev += static_cast<float>(q) * (1.f - beta_f);
  }
  // tf_res: no temporal folding changes; tf_select is not coded when both choices agree.
  {
    uint32_t budget = static_cast<uint32_t>(len) * 8;
    uint32_t tell = static_cast<uint32_t>(enc.tell());
    int logp = 4;
    const uint32_t tf_select_rsv = 1;
    budget -= tf_select_rsv;
    for (int i = 0; i < kMaxBands; i++) {
      if (tell + static_cast<uint32_t>(logp) <= budget) {
        enc.bit_logp(static_cast<unsigned>(logp), 0);
        tell = static_cast<uint32_t>(enc.tell());
      }
      logp = 5;
    }
    // LM=3, isTransient=0, tf_changed=0: kCeltTfSelect[24] == kCeltTfSelect[26], so no tf_select bit.
  }
  enc.icdf(kCeltSpreadIcdf, 5, kSpreadNormal);
  int cap[kMaxBands], offsets[kMaxBands] = {};
  init_caps(cap, kLM);
  int dynalloc_logp = 6;
  int32_t total_bits = total_bits0 << kBitRes;
  int32_t tellf = static_cast<int32_t>(enc.tell_frac());
  for (int i = 0; i < kMaxBands; i++) {
    const int width = (eband(i + 1) - eband(i)) << kLM;
    const int quanta = imin(width << kBitRes, imax(6 << kBitRes, width));
    (void)quanta;
    int dynalloc_loop_logp = dynalloc_logp;
    int boost = 0;
    while (tellf + (dynalloc_loop_logp << kBitRes) < total_bits && boost < cap[i]) {
      enc.bit_logp(static_cast<unsigned>(dynalloc_loop_logp), 0);   // no boost
      tellf = static_cast<int32_t>(enc.tell_frac());
      break;
    }
    offsets[i] = boost;
  }
  const int alloc_trim = 5;
  if (tellf + (6 << kBitRes) <= total_bits) enc.icdf(kCeltTrimIcdf, 7, alloc_trim);
  int32_t bits = (total_bits0 << kBitRes) - static_cast<int32_t>(enc.tell_frac()) - 1;
  Allocation alloc;
  const int codedBands = compute_allocation_enc(0, kMaxBands, offsets, cap, alloc_trim, bits, &alloc.balance, alloc.pulses, alloc.ebits,
                                                alloc.fine_priority, kLM, enc);
  // Fine energy (raw bits) and the reconstructed band energies.
  float band_e[kMaxBands] = {};
  for (int i = 0; i < kMaxBands; i++) {
    float e = coarse[i];
    const int fq = alloc.ebits[i];
    if (fq > 0) {
      const int levels = 1 << fq;
      int q2 = static_cast<int>((target_e[i] - e + 0.5f) * static_cast<float>(levels) - 0.5f);
      q2 = q2 < 0 ? 0 : q2 >= levels ? levels - 1 : q2;
      enc.bits(static_cast<unsigned>(fq), static_cast<uint32_t>(q2));
      e += (static_cast<float>(q2) + 0.5f) * static_cast<float>(1 << (14 - fq)) * (1.f / 16384) - 0.5f;
    }
    band_e[i] = e;
  }
  // Normalized target spectrum for the quantizer.
  for (int i = 0; i < kMaxBands; i++) {
    const int a = kM * eband(i), b = kM * eband(i + 1);
    const float g = exp2_approx(band_e[i] + eMeans(i));
    const float inv = g > 1e-20f ? 1.f / g : 0.f;
    for (int k = a; k < b; k++) w->T[k] = w->H[k] * inv;
  }
  // Pulses: this is quant_all_bands for one channel, all bands, long block.
  int32_t balance = alloc.balance;
  const int32_t qtotal = total_bits0 << kBitRes;
  BoolCtx ctx;
  ctx.ec = &enc;
  ctx.spread = kSpreadNormal;
  for (int i = 0; i < kMaxBands; i++) {
    ctx.i = i;
    const int32_t tell = static_cast<int32_t>(enc.tell_frac());
    if (i != 0) balance -= tell;
    ctx.remaining_bits = qtotal - tell - 1;
    int b;
    if (i <= codedBands - 1) {
      const int32_t curr_balance = balance / imin(3, codedBands - i);
      b = imax(0, imin(16383, static_cast<int>(i32min(ctx.remaining_bits + 1, alloc.pulses[i] + curr_balance))));
    } else {
      b = 0;
    }
    const int N = kM * (eband(i + 1) - eband(i));
    partition_enc(ctx, w->T + kM * eband(i), N, b, 1, kLM, w->vq, w->u, w->iy, w->high, w->low, w->ks);
    balance += alloc.pulses[i] + tell;
  }
  // Finalise energy: the decoder reads one raw bit per band with fine_priority 0 then 1 while bits remain.
  {
    int bits_left = total_bits0 - enc.tell();
    for (int prio = 0; prio < 2; prio++) {
      for (int i = 0; i < kMaxBands && bits_left >= 1; i++) {
        if (alloc.ebits[i] >= kMaxFineBits || alloc.fine_priority[i] != prio) continue;
        const int bit = target_e[i] > band_e[i] ? 1 : 0;
        enc.bits(1, static_cast<uint32_t>(bit));
        band_e[i] += (static_cast<float>(bit) - 0.5f) * static_cast<float>(1 << (14 - alloc.ebits[i] - 1)) * (1.f / 16384);
        bits_left--;
      }
    }
  }
  if (!enc.write_to(dst, len) || !enc.ok) return false;
  *out_len = len;
  return true;
}

}  // namespace

bool encode_opus(const AudioData& audio, uint32_t bitrate_bps, ByteBuffer* out) {
  if (!out) return false;
  out->clear();
  auto fail = [&]() {
    out->clear();
    return false;
  };
  if (audio.empty() || audio.frame_count() == 0 || audio.format().channels < 1 || audio.format().channels > 2) return fail();
  const uint32_t rate = audio.format().sample_rate;
  if (rate < 4000 || rate > 192000) return fail();
  const uint32_t channels = audio.format().channels;
  const uint64_t n48 = (audio.frame_count() * 48000ull + rate / 2) / rate;
  if (n48 == 0 || n48 > (uint64_t{1} << 31)) return fail();
  const uint64_t total_out = n48 + kPreSkip;
  const uint64_t frame_count = (total_out + kFrame - 1) / kFrame;
  if (frame_count == 0 || frame_count > 1000000) return fail();
  uint32_t bitrate = bitrate_bps ? bitrate_bps : 96000;
  if (bitrate < 32000) bitrate = 32000;
  if (bitrate > 256000) bitrate = 256000;
  int target_len = static_cast<int>(bitrate / 400);
  if (target_len < 120) target_len = 120;
  if (target_len > 600) target_len = 600;

  // OpusHead (19 bytes), OpusTags.
  ByteBuffer head(out->allocator()), tags(out->allocator());
  if (!head.append(ConstByteView(reinterpret_cast<const uint8_t*>("OpusHead"), 8)) || !head.put8(1) || !head.put8(static_cast<uint8_t>(channels)) ||
      !head.put8(static_cast<uint8_t>(kPreSkip & 0xFF)) || !head.put8(static_cast<uint8_t>(kPreSkip >> 8)) || !head.put8(static_cast<uint8_t>(rate)) ||
      !head.put8(static_cast<uint8_t>(rate >> 8)) || !head.put8(static_cast<uint8_t>(rate >> 16)) || !head.put8(static_cast<uint8_t>(rate >> 24)) ||
      !head.put8(0) || !head.put8(0) || !head.put8(0) || !tags.append(ConstByteView(reinterpret_cast<const uint8_t*>("OpusTags"), 8)) ||
      !tags.put8(12) || !tags.put8(0) || !tags.put8(0) || !tags.put8(0) || !tags.append(ConstByteView(reinterpret_cast<const uint8_t*>("TheoryCraftOS"), 12)) ||
      !tags.put8(0) || !tags.put8(0) || !tags.put8(0) || !tags.put8(0))
    return fail();
  const uint32_t serial = 0x54434F53u;
  uint32_t sequence = 0;
  {
    const ConstByteView packet = head.view();
    if (!ogg::page(out, ogg::kFirst, 0, serial, sequence++, &packet, 1)) return fail();
    const ConstByteView packet2 = tags.view();
    if (!ogg::page(out, 0, 0, serial, sequence++, &packet2, 1)) return fail();
  }
  // One work block on the heap (the audio allocator) rather than a large stack frame.
  auto work = UniquePointer<FrameWork>::make(out->allocator());
  if (!work) return fail();
  // One audio packet per page.
  for (uint64_t f = 0; f < frame_count; f++) {
    int len = target_len;
    uint8_t buffer[kMaxBytes];
    bool encoded = false;
    for (int tries = 0; tries < 64 && len + 1 <= kMaxBytes; tries++) {
      if (encode_frame_celt(audio, n48, f, len, work.get(), buffer + 1, &len)) {
        encoded = true;
        break;
      }
      len += 1;
    }
    if (!encoded) return fail();
    buffer[0] = 0xF8;   // CELT-only, full band, 20 ms, one mono frame
    const bool last = (f + 1 == frame_count);
    const uint64_t audio_frames_done = (f + 1) * kFrame;
    const uint64_t pos = audio_frames_done < total_out ? audio_frames_done : total_out;
    const int64_t granule = last ? static_cast<int64_t>(kPreSkip + n48) : static_cast<int64_t>(pos);
    const ConstByteView packet(buffer, static_cast<uint64_t>(len + 1));
    if (!ogg::page(out, last ? ogg::kLast : 0, granule, serial, sequence++, &packet, 1)) return fail();
  }
  return true;
}

}  // namespace opus

bool encode_opus(const AudioData& audio, uint32_t bitrate_bps, ByteBuffer* out) { return opus::encode_opus(audio, bitrate_bps, out); }

}  // namespace media
