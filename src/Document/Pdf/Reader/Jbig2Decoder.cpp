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

#include "Document/Pdf/Reader/ImageDecoders.hpp"
#include "Document/Pdf/Reader/MqDecoder.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace document::pdf {

namespace {

constexpr uint32_t kMaxSymbols = 1u << 17;
constexpr uint32_t kOverrun = 64;   // bytes past the end of arithmetic data after which a region is given up
constexpr int32_t kOutOfBand = INT32_MAX;

// A picture of one bit per pixel, kept as a byte each: every template reads pixels one by one.
struct Plane {
  explicit Plane(allocators::IAllocator& allocator) : pixels(allocator) {}
  uint32_t width = 0, height = 0;
  List<uint8_t> pixels;
  [[nodiscard]] bool reset(uint32_t w, uint32_t h, uint8_t value) {
    width = w;
    height = h;
    pixels.clear();
    if (uint64_t{w} * h > kMaxImagePixels || !pixels.resize(uint64_t{w} * h)) [[unlikely]] return false;
    if (value) pixels.view().fill(1);
    return true;
  }
  ArrayView<uint8_t> row(uint32_t y) { return pixels.view().subview(uint64_t{y} * width, width); }
  // 0 outside.
  uint32_t at(int64_t x, int64_t y) const { return x >= 0 && y >= 0 && x < width && y < height ? pixels[static_cast<uint64_t>(y) * width + static_cast<uint64_t>(x)] : 0; }
};

enum class Combine : uint8_t { Or, And, Xor, Xnor, Replace };

void put(Plane& to, const Plane& from, int64_t x, int64_t y, Combine how) {
  for (uint32_t fy = 0; fy < from.height; ++fy) {
    const int64_t ty = y + fy;
    if (ty < 0 || ty >= to.height) continue;
    const int64_t first = x < 0 ? -x : 0, last = x + from.width > to.width ? static_cast<int64_t>(to.width) - x : from.width;
    if (first >= last) return;
    const uint64_t n = static_cast<uint64_t>(last - first);
    const ArrayView<uint8_t> t = to.row(static_cast<uint32_t>(ty)).subview(static_cast<uint64_t>(x + first), n);
    const ArrayView<const uint8_t> f = from.pixels.view().subview(uint64_t{fy} * from.width + static_cast<uint64_t>(first), n);
    for (uint64_t i = 0; i < n; ++i) {
      const uint8_t a = t[i], b = f[i];
      t[i] = how == Combine::Or ? a | b : how == Combine::And ? a & b : how == Combine::Xor ? a ^ b : how == Combine::Xnor ? (a ^ b ^ 1) : b;
    }
  }
}

// ---- Whole numbers, coded arithmetically (annex A) and with Huffman codes (annex B)

struct IntegerContexts {
  MqDecoder::Context c[512] = {};
};

int32_t decode_integer(MqDecoder& mq, IntegerContexts& contexts) {
  uint32_t previous = 1;
  const auto bit = [&] {
    const uint32_t d = mq.decode(contexts.c[previous]);
    previous = previous < 256 ? previous << 1 | d : ((previous << 1 | d) & 511) | 256;
    return d;
  };
  const auto bits = [&](uint32_t n) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v = v << 1 | bit();
    return v;
  };
  const uint32_t negative = bit();
  uint64_t v;
  if (!bit()) v = bits(2);
  else if (!bit()) v = uint64_t{bits(4)} + 4;
  else if (!bit()) v = uint64_t{bits(6)} + 20;
  else if (!bit()) v = uint64_t{bits(8)} + 84;
  else if (!bit()) v = uint64_t{bits(12)} + 340;
  else v = uint64_t{bits(32)} + 4436;
  if (negative && v == 0) return kOutOfBand;
  if (v > 0x7FFFFFF0) v = 0x7FFFFFF0;
  return negative ? -static_cast<int32_t>(v) : static_cast<int32_t>(v);
}

struct BitReader {
  ConstByteView data;
  uint64_t at = 0;
  uint32_t bit() {
    const uint32_t v = at / 8 < data.size() ? data[at / 8] >> (7 - at % 8) & 1 : 0;
    ++at;
    return v;
  }
  uint32_t take(uint32_t n) {
    uint32_t v = 0;
    while (n-- > 0) v = v << 1 | bit();
    return v;
  }
  void align() { at = (at + 7) & ~uint64_t{7}; }
  bool at_end() const { return at / 8 > data.size() + 8; }
  ConstByteView rest() const { return at / 8 < data.size() ? data.dropped(at / 8) : ConstByteView(); }
};

struct HuffmanLine {
  int32_t low;
  uint8_t prefix, range;   // lengths in bits
  enum class Kind : uint8_t { Normal, Lower, OutOfBand } kind = Kind::Normal;
};

class HuffmanTable {
 public:
  explicit HuffmanTable(allocators::IAllocator& allocator) : lines_(allocator) {}
  // The lines in their order in the table; the codes follow from it (B.3).
  [[nodiscard]] bool build(ArrayView<const HuffmanLine> lines) {
    lines_.clear();
    uint32_t counts[33] = {};
    for (const HuffmanLine& l : lines) ++counts[l.prefix <= 32 ? l.prefix : 0];
    counts[0] = 0;
    uint64_t code = 0;
    uint32_t index = 0;
    for (uint32_t length = 1; length <= 32; ++length) {
      code = (code + counts[length - 1]) << 1;
      first_code_[length] = code;
      first_index_[length] = index;
      counts_[length] = counts[length];
      index += counts[length];
      if (counts[length] != 0)
        for (const HuffmanLine& l : lines)
          if (l.prefix == length && !lines_.push_back(l)) [[unlikely]] return false;
    }
    return true;
  }
  // kOutOfBand for the code that says so, and for what is no code.
  int32_t decode(BitReader& bits, bool* bad) const {
    uint64_t code = 0;
    for (uint32_t length = 1; length <= 32; ++length) {
      code = code << 1 | bits.bit();
      if (code < first_code_[length] || code - first_code_[length] >= counts_[length]) continue;
      const HuffmanLine& l = lines_[first_index_[length] + (code - first_code_[length])];
      if (l.kind == HuffmanLine::Kind::OutOfBand) return kOutOfBand;
      const int64_t offset = bits.take(l.range), v = l.kind == HuffmanLine::Kind::Lower ? l.low - offset : l.low + offset;
      return static_cast<int32_t>(v < -0x7FFFFFF0 ? -0x7FFFFFF0 : v > 0x7FFFFFF0 ? 0x7FFFFFF0 : v);
    }
    *bad = true;
    return kOutOfBand;
  }

 private:
  List<HuffmanLine> lines_;
  uint64_t first_code_[33] = {};
  uint32_t first_index_[33] = {}, counts_[33] = {};
};

constexpr HuffmanLine::Kind kLow = HuffmanLine::Kind::Lower, kOob = HuffmanLine::Kind::OutOfBand;
constexpr HuffmanLine kB1[] = {{0, 1, 4}, {16, 2, 8}, {272, 3, 16}, {65808, 3, 32}};
constexpr HuffmanLine kB2[] = {{0, 1, 0}, {1, 2, 0}, {2, 3, 0}, {3, 4, 3}, {11, 5, 6}, {75, 6, 32}, {0, 6, 0, kOob}};
constexpr HuffmanLine kB3[] = {{-256, 8, 8}, {0, 1, 0}, {1, 2, 0}, {2, 3, 0}, {3, 4, 3}, {11, 5, 6}, {-257, 8, 32, kLow}, {75, 7, 32}, {0, 6, 0, kOob}};
constexpr HuffmanLine kB4[] = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}, {4, 4, 3}, {12, 5, 6}, {76, 5, 32}};
constexpr HuffmanLine kB5[] = {{-255, 7, 8}, {1, 1, 0}, {2, 2, 0}, {3, 3, 0}, {4, 4, 3}, {12, 5, 6}, {-256, 7, 32, kLow}, {76, 6, 32}};
constexpr HuffmanLine kB6[] = {{-2048, 5, 10}, {-1024, 4, 9}, {-512, 4, 8}, {-256, 4, 7}, {-128, 5, 6}, {-64, 5, 5}, {-32, 4, 5}, {0, 2, 7}, {128, 3, 7}, {256, 3, 8}, {512, 4, 9}, {1024, 4, 10}, {-2049, 6, 32, kLow}, {2048, 6, 32}};
constexpr HuffmanLine kB7[] = {{-1024, 4, 9}, {-512, 3, 8}, {-256, 4, 7}, {-128, 5, 6}, {-64, 5, 5}, {-32, 4, 5}, {0, 4, 5}, {32, 5, 5}, {64, 5, 6}, {128, 4, 7}, {256, 3, 8}, {512, 3, 9}, {1024, 3, 10}, {-1025, 5, 32, kLow}, {2048, 5, 32}};
constexpr HuffmanLine kB8[] = {{-15, 8, 3}, {-7, 9, 1}, {-5, 8, 1}, {-3, 9, 0}, {-2, 7, 0}, {-1, 4, 0}, {0, 2, 1}, {2, 5, 0}, {3, 6, 0}, {4, 3, 4}, {20, 6, 1}, {22, 4, 4}, {38, 4, 5}, {70, 5, 6}, {134, 5, 7}, {262, 6, 7}, {390, 7, 8}, {646, 6, 10}, {-16, 9, 32, kLow}, {1670, 9, 32}, {0, 2, 0, kOob}};
constexpr HuffmanLine kB9[] = {{-31, 8, 4}, {-15, 9, 2}, {-11, 8, 2}, {-7, 9, 1}, {-5, 7, 1}, {-3, 4, 1}, {-1, 3, 1}, {1, 3, 1}, {3, 5, 1}, {5, 6, 1}, {7, 3, 5}, {39, 6, 2}, {43, 4, 5}, {75, 4, 6}, {139, 5, 7}, {267, 5, 8}, {523, 6, 8}, {779, 7, 9}, {1291, 6, 11}, {-32, 9, 32, kLow}, {3339, 9, 32}, {0, 2, 0, kOob}};
constexpr HuffmanLine kB10[] = {{-21, 7, 4}, {-5, 8, 0}, {-4, 7, 0}, {-3, 5, 0}, {-2, 2, 2}, {2, 5, 0}, {3, 6, 0}, {4, 7, 0}, {5, 8, 0}, {6, 2, 6}, {70, 5, 5}, {102, 6, 5}, {134, 6, 6}, {198, 6, 7}, {326, 6, 8}, {582, 6, 9}, {1094, 6, 10}, {2118, 7, 11}, {-22, 8, 32, kLow}, {4166, 8, 32}, {0, 2, 0, kOob}};
constexpr HuffmanLine kB11[] = {{1, 1, 0}, {2, 2, 1}, {4, 4, 0}, {5, 4, 1}, {7, 5, 1}, {9, 5, 2}, {13, 6, 2}, {17, 7, 2}, {21, 7, 3}, {29, 7, 4}, {45, 7, 5}, {77, 7, 6}, {141, 7, 32}};
constexpr HuffmanLine kB12[] = {{1, 1, 0}, {2, 2, 0}, {3, 3, 1}, {5, 5, 0}, {6, 5, 1}, {8, 6, 1}, {10, 7, 0}, {11, 7, 1}, {13, 7, 2}, {17, 7, 3}, {25, 7, 4}, {41, 8, 5}, {73, 8, 32}};
constexpr HuffmanLine kB13[] = {{1, 1, 0}, {2, 3, 0}, {3, 4, 0}, {4, 5, 0}, {5, 4, 1}, {7, 3, 3}, {15, 6, 1}, {17, 6, 2}, {21, 6, 3}, {29, 6, 4}, {45, 6, 5}, {77, 7, 6}, {141, 7, 32}};
constexpr HuffmanLine kB14[] = {{-2, 3, 0}, {-1, 3, 0}, {0, 1, 0}, {1, 3, 0}, {2, 3, 0}};
constexpr HuffmanLine kB15[] = {{-24, 7, 4}, {-8, 6, 2}, {-4, 5, 1}, {-2, 4, 0}, {-1, 3, 0}, {0, 1, 0}, {1, 3, 0}, {2, 4, 0}, {3, 5, 1}, {5, 6, 2}, {9, 7, 4}, {-25, 7, 32, kLow}, {25, 7, 32}};
const ArrayView<const HuffmanLine> standard_lines(uint32_t i) {
  switch (i) {
    case 1: return kB1; case 2: return kB2; case 3: return kB3; case 4: return kB4; case 5: return kB5; case 6: return kB6; case 7: return kB7; case 8: return kB8;
    case 9: return kB9; case 10: return kB10; case 11: return kB11; case 12: return kB12; case 13: return kB13; case 14: return kB14; default: return kB15;
  }
}

// ---- Regions

struct Adaptive {
  int8_t x[4] = {3, -3, 2, -2}, y[4] = {-1, -1, -2, -2};
};

constexpr uint32_t kGenericContexts = 1u << 16, kRefinementContexts = 1u << 13;

// 6.2: every pixel by those around it. `skip` (may be null) marks pixels that are 0 without being coded.
void decode_generic(MqDecoder& mq, ArrayView<MqDecoder::Context> contexts, uint32_t form, bool typical, const Adaptive& a, const Plane* skip, Plane* out) {
  constexpr uint32_t kTypical[4] = {0x9B25, 0x0795, 0x00E5, 0x0195};
  bool same = false;
  const uint32_t width = out->width;
  for (uint32_t y = 0; y < out->height; ++y) {
    if (mq.overrun() > kOverrun) return;
    if (typical) {
      same ^= mq.decode(contexts[kTypical[form]]) != 0;
      if (same) {
        if (y != 0) (void)out->row(y).copy_from(ArrayView<const uint8_t>(out->row(y - 1)));
        continue;
      }
    }
    const ArrayView<uint8_t> row = out->row(y);
    const ArrayView<const uint8_t> above = y >= 1 ? ArrayView<const uint8_t>(out->row(y - 1)) : ArrayView<const uint8_t>(), top = y >= 2 ? ArrayView<const uint8_t>(out->row(y - 2)) : ArrayView<const uint8_t>();
    const auto up1 = [&](uint32_t x) -> uint32_t { return x < above.size() ? above[x] : 0; };
    const auto up2 = [&](uint32_t x) -> uint32_t { return x < top.size() ? top[x] : 0; };
    // Windows that slide along the rows: the pixels before x in this one, and those around x in the two above, the rightmost in the lowest bit.
    uint32_t line0 = 0, line1 = up1(0) << 1 | up1(1), line2 = up2(0) << 1 | up2(1);
    for (uint32_t x = 0; x < width; ++x) {
      const uint32_t r1 = up1(x + 2), r2 = up2(x + 2);   // two to the right
      const auto near = [&](uint32_t i) { return out->at(int64_t{x} + a.x[i], int64_t{y} + a.y[i]); };
      uint32_t c;
      switch (form) {
        case 0: c = (line0 & 15) | near(0) << 4 | ((line1 << 1 | r1) & 31) << 5 | near(1) << 10 | near(2) << 11 | (line2 & 7) << 12 | near(3) << 15; break;
        case 1: c = (line0 & 7) | near(0) << 3 | ((line1 << 1 | r1) & 31) << 4 | ((line2 << 1 | r2) & 15) << 9; break;
        case 2: c = (line0 & 3) | near(0) << 2 | (line1 & 15) << 3 | (line2 & 7) << 7; break;
        default: c = (line0 & 15) | near(0) << 4 | (line1 & 31) << 5; break;
      }
      const uint32_t v = skip && skip->at(x, y) ? 0 : mq.decode(contexts[c]);
      row[x] = static_cast<uint8_t>(v);
      line0 = line0 << 1 | v;
      line1 = line1 << 1 | r1;
      line2 = line2 << 1 | r2;
    }
  }
}

// 6.3: a picture by another that is nearly the same, moved by dx, dy.
void decode_refinement(MqDecoder& mq, ArrayView<MqDecoder::Context> contexts, uint32_t form, bool typical, const Adaptive& a, const Plane& from, int64_t dx, int64_t dy, Plane* out) {
  bool same = false;
  for (uint32_t y = 0; y < out->height; ++y) {
    if (mq.overrun() > kOverrun) return;
    if (typical) same ^= mq.decode(contexts[form == 0 ? 0x100 : 0x080]) != 0;
    const ArrayView<uint8_t> row = out->row(y);
    const int64_t ry = int64_t{y} - dy;
    for (uint32_t x = 0; x < out->width; ++x) {
      const int64_t rx = int64_t{x} - dx;
      const auto r = [&](int64_t i, int64_t k) { return from.at(rx + i, ry + k); };
      const auto o = [&](int64_t i, int64_t k) { return out->at(int64_t{x} + i, int64_t{y} + k); };
      if (same) {
        const uint32_t sum = r(-1, -1) + r(0, -1) + r(1, -1) + r(-1, 0) + r(0, 0) + r(1, 0) + r(-1, 1) + r(0, 1) + r(1, 1);
        if (sum == 0 || sum == 9) {
          row[x] = sum != 0;
          continue;
        }
      }
      const uint32_t c = form == 0 ? o(-1, 0) | o(1, -1) << 1 | o(0, -1) << 2 | o(a.x[0], a.y[0]) << 3 | r(1, 1) << 4 | r(0, 1) << 5 | r(-1, 1) << 6 | r(1, 0) << 7 | r(0, 0) << 8 | r(-1, 0) << 9 | r(1, -1) << 10 |
                                         r(0, -1) << 11 | r(a.x[1], a.y[1]) << 12
                                   : o(-1, 0) | o(1, -1) << 1 | o(0, -1) << 2 | o(-1, -1) << 3 | r(1, 1) << 4 | r(0, 1) << 5 | r(1, 0) << 6 | r(0, 0) << 7 | r(-1, 0) << 8 | r(0, -1) << 9;
      row[x] = static_cast<uint8_t>(mq.decode(contexts[c]));
    }
  }
}

// Fax rows as a plane; `used` is how many bytes they took.
[[nodiscard]] bool decode_mmr(allocators::IAllocator& allocator, ConstByteView data, Plane* out, uint64_t* used) {
  FaxParameters p;
  p.k = -1;
  p.columns = out->width;
  p.rows = out->height;
  p.black_is_one = true;
  ByteBuffer rows(allocator);
  *used = 0;
  if (out->width == 0 || out->height == 0) return true;
  if (!decode_fax(data, p, &rows, used)) [[unlikely]] return false;
  const uint64_t stride = (uint64_t{out->width} + 7) / 8;
  for (uint32_t y = 0; y < out->height; ++y) {
    const ArrayView<uint8_t> row = out->row(y);
    const ConstByteView from = rows.view().subview(y * stride, stride);
    for (uint32_t x = 0; x < out->width; ++x) row[x] = from[x / 8] >> (7 - x % 8) & 1;
  }
  return true;
}

using Symbol = SharedPointer<Plane>;

struct TextContexts {
  explicit TextContexts(allocators::IAllocator& allocator) : id(allocator) {}
  IntegerContexts dt, fs, ds, it, ri, rdw, rdh, rdx, rdy;
  List<MqDecoder::Context> id;
};

struct TextParameters {
  bool huffman = false, refine = false, transposed = false;
  uint32_t instances = 0, strips = 1, strips_log = 0, code_length = 0, corner = 1, refinement_form = 0;
  uint8_t fill = 0;
  Combine combine = Combine::Or;
  int32_t offset = 0;
  Adaptive refinement_adaptive;
  const HuffmanTable *fs = nullptr, *ds = nullptr, *dt = nullptr, *rdw = nullptr, *rdh = nullptr, *rdx = nullptr, *rdy = nullptr, *rsize = nullptr, *ids = nullptr;
};

uint32_t decode_id(MqDecoder& mq, List<MqDecoder::Context>& contexts, uint32_t length) {
  uint32_t previous = 1;
  for (uint32_t i = 0; i < length; ++i) previous = previous << 1 | mq.decode(contexts[previous]);
  return previous - (1u << length);
}

// 6.4: symbols put next to each other. False if the data makes no sense or memory ran out.
bool decode_text(allocators::IAllocator& allocator, const TextParameters& p, ArrayView<const Symbol> symbols, MqDecoder* mq, BitReader* bits, TextContexts* c, ArrayView<MqDecoder::Context> refinement, Plane* out) {
  bool bad = false;
  const auto number = [&](const HuffmanTable* table, IntegerContexts* contexts) { return p.huffman ? table->decode(*bits, &bad) : decode_integer(*mq, *contexts); };
  const auto ended = [&] { return p.huffman ? bits->at_end() : mq->overrun() > kOverrun; };
  IntegerContexts none;
  TextContexts* x = c;
  int64_t strip = -int64_t{number(p.dt, x ? &x->dt : &none)} * p.strips, first = 0;
  uint32_t n = 0;
  while (n < p.instances) {
    const int32_t dt = number(p.dt, x ? &x->dt : &none);
    if (dt == kOutOfBand || bad || ended()) return false;
    strip += int64_t{dt} * p.strips;
    const int32_t dfs = number(p.fs, x ? &x->fs : &none);
    if (dfs == kOutOfBand || bad) return false;
    first += dfs;
    int64_t s = first;
    for (bool start = true;; start = false) {
      if (!start) {
        const int32_t ds = number(p.ds, x ? &x->ds : &none);
        if (bad || ended()) return false;
        if (ds == kOutOfBand) break;
        s += int64_t{ds} + p.offset;
      }
      if (n >= p.instances) break;   // (the strip's end was still to come)
      const int32_t within = p.strips == 1 ? 0 : p.huffman ? static_cast<int32_t>(bits->take(p.strips_log)) : decode_integer(*mq, x->it);
      if (within == kOutOfBand) return false;
      const int64_t t = strip + within;
      const int32_t id = p.huffman ? p.ids->decode(*bits, &bad) : static_cast<int32_t>(decode_id(*mq, x->id, p.code_length));
      if (bad || id < 0 || static_cast<uint64_t>(id) >= symbols.size()) return false;
      Symbol symbol = symbols[static_cast<uint64_t>(id)];
      if (!symbol) return false;
      const bool refined = p.refine && (p.huffman ? bits->bit() != 0 : decode_integer(*mq, x->ri) == 1);
      if (refined) {
        const int32_t rdw = number(p.rdw, x ? &x->rdw : &none), rdh = number(p.rdh, x ? &x->rdh : &none), rdx = number(p.rdx, x ? &x->rdx : &none), rdy = number(p.rdy, x ? &x->rdy : &none);
        const int64_t w = int64_t{symbol->width} + rdw, h = int64_t{symbol->height} + rdh;
        if (bad || rdw == kOutOfBand || rdh == kOutOfBand || rdx == kOutOfBand || rdy == kOutOfBand || w < 0 || h < 0 || w > 65535 || h > 65535) return false;
        Symbol made = Symbol::make(allocator, allocator);
        if (!made || !made->reset(static_cast<uint32_t>(w), static_cast<uint32_t>(h), 0)) [[unlikely]] return false;
        const int64_t dx = (rdw >> 1) + int64_t{rdx}, dy = (rdh >> 1) + int64_t{rdy};
        if (p.huffman) {
          const int32_t size = p.rsize->decode(*bits, &bad);
          if (bad || size < 0 || size == kOutOfBand) return false;
          bits->align();
          MqDecoder own(bits->rest().at_most(static_cast<uint64_t>(size)));
          decode_refinement(own, refinement, p.refinement_form, false, p.refinement_adaptive, *symbol, dx, dy, made.get());
          bits->at += static_cast<uint64_t>(size) * 8;
        } else {
          decode_refinement(*mq, refinement, p.refinement_form, false, p.refinement_adaptive, *symbol, dx, dy, made.get());
        }
        symbol = made;
      }
      const int64_t w = symbol->width, h = symbol->height;
      const bool right = p.corner >= 2, top = (p.corner & 1) != 0;   // 0 bottom left, 1 top left, 2 bottom right, 3 top right
      if (!p.transposed && right) s += w - 1;
      if (p.transposed && !top) s += h - 1;
      const int64_t along_x = p.transposed ? t : s, along_y = p.transposed ? s : t;
      put(*out, *symbol, right ? along_x - w + 1 : along_x, top ? along_y : along_y - h + 1, p.combine);
      if (!p.transposed && !right) s += w - 1;
      if (p.transposed && top) s += h - 1;
      ++n;
    }
  }
  return true;
}

uint32_t bits_for(uint64_t count) {   // ceil(log2(count))
  uint32_t n = 0;
  while ((uint64_t{1} << n) < count) ++n;
  return n;
}

// ---- Segments

struct Segment {
  explicit Segment(allocators::IAllocator& allocator) : references(allocator), symbols(allocator), generic(allocator), refinement(allocator), table(allocator) {}
  uint32_t number = 0, type = 0;
  ConstByteView data;
  List<uint32_t> references;
  // What it leaves for others.
  List<Symbol> symbols;              // a symbol or pattern dictionary
  Symbol plane;                      // an intermediate region
  List<MqDecoder::Context> generic, refinement;
  uint32_t form = 0, refinement_form = 0;
  Adaptive adaptive, refinement_adaptive;
  HuffmanTable table;
};

class Decoder {
 public:
  Decoder(allocators::IAllocator& allocator, Plane& page) : allocator_(allocator), page_(page), segments_(allocator) {}
  void read(ConstByteView data);

 private:
  struct Region {
    uint32_t width = 0, height = 0, x = 0, y = 0;
    Combine combine = Combine::Or;
  };
  static bool read_region(ByteReader& in, Region* r);
  static void read_adaptive(ByteReader& in, uint32_t count, Adaptive* a) {
    for (uint32_t i = 0; i < count; ++i) {
      a->x[i] = static_cast<int8_t>(in.u8());
      a->y[i] = static_cast<int8_t>(in.u8());
    }
  }
  const Segment* find(uint32_t number) const {
    for (uint64_t i = segments_.count(); i-- > 0;)
      if (segments_[i]->number == number) return segments_[i].get();
    return nullptr;
  }
  bool finish_region(Segment& s, const Region& r, const Symbol& plane, bool immediate);
  bool symbol_dictionary(Segment& s);
  bool text_region(Segment& s);
  bool pattern_dictionary(Segment& s);
  bool halftone_region(Segment& s);
  bool generic_region(Segment& s);
  bool refinement_region(Segment& s);
  void page_information(Segment& s);
  bool custom_table(Segment& s);
  // A table of the standard, or the next one among the segments this one refers to.
  const HuffmanTable* table(uint32_t standard);
  const HuffmanTable* next_custom(const Segment& s, uint32_t* at);
  [[nodiscard]] bool gather_symbols(const Segment& s, List<Symbol>* out);

  allocators::IAllocator& allocator_;
  Plane& page_;
  List<UniquePointer<Segment>> segments_;
  UniquePointer<HuffmanTable> standard_[16];
  uint64_t budget_ = 2 * kMaxImagePixels;   // pixels that may still be made: a few bytes can ask for many
  Symbol make_plane(uint64_t w, uint64_t h, uint8_t value) {
    Symbol s;
    if (w > UINT32_MAX || h > UINT32_MAX || (h != 0 && w > budget_ / h)) return s;
    budget_ -= w * h;
    s = Symbol::make(allocator_, allocator_);
    if (s && !s->reset(static_cast<uint32_t>(w), static_cast<uint32_t>(h), value)) [[unlikely]] s = nullptr;
    return s;
  }
};

const HuffmanTable* Decoder::table(uint32_t standard) {
  UniquePointer<HuffmanTable>& t = standard_[standard];
  if (!t) {
    t = UniquePointer<HuffmanTable>::make(allocator_, allocator_);
    if (!t || !t->build(standard_lines(standard))) [[unlikely]] {
      t.reset();
      return nullptr;
    }
  }
  return t.get();
}

const HuffmanTable* Decoder::next_custom(const Segment& s, uint32_t* at) {
  while (*at < s.references.count()) {
    const Segment* r = find(s.references[(*at)++]);
    if (r && r->type == 53) return &r->table;
  }
  return nullptr;
}

bool Decoder::gather_symbols(const Segment& s, List<Symbol>* out) {
  for (const uint32_t number : s.references) {
    const Segment* r = find(number);
    if (r && r->type == 0 && !out->append(r->symbols.view())) [[unlikely]] return false;
  }
  return true;
}

bool Decoder::read_region(ByteReader& in, Region* r) {
  r->width = in.be32();
  r->height = in.be32();
  r->x = in.be32();
  r->y = in.be32();
  const uint32_t how = in.u8() & 7;
  r->combine = how <= 4 ? static_cast<Combine>(how) : Combine::Or;
  return in.ok();
}

bool Decoder::finish_region(Segment& s, const Region& r, const Symbol& plane, bool immediate) {
  if (immediate) put(page_, *plane, r.x, r.y, r.combine);
  else s.plane = plane;
  return true;
}

void Decoder::page_information(Segment& s) {
  ByteReader in(s.data);
  (void)in.skip(16);
  const uint32_t flags = in.u8();
  if (in.ok() && (flags & 4)) page_.pixels.view().fill(1);
}

bool Decoder::custom_table(Segment& s) {
  ByteReader in(s.data);
  const uint32_t flags = in.u8();
  const int64_t low = static_cast<int32_t>(in.be32()), high = static_cast<int32_t>(in.be32());
  if (!in.ok() || low > high) return false;
  const uint32_t prefix_bits = (flags >> 1 & 7) + 1, range_bits = (flags >> 4 & 7) + 1;
  BitReader bits{s.data, 72};
  List<HuffmanLine> lines(allocator_);
  int64_t at = low;
  while (at < high && !bits.at_end() && lines.count() < 65536) {
    const uint8_t prefix = static_cast<uint8_t>(bits.take(prefix_bits)), range = static_cast<uint8_t>(bits.take(range_bits));
    if (range > 32 || prefix > 32) return false;
    if (!lines.push_back({static_cast<int32_t>(at), prefix, range})) [[unlikely]] return false;
    at += int64_t{1} << range;
  }
  const uint8_t below = static_cast<uint8_t>(bits.take(prefix_bits)), above = static_cast<uint8_t>(bits.take(prefix_bits));
  if (!lines.push_back({static_cast<int32_t>(low - 1), below, 32, kLow}) || !lines.push_back({static_cast<int32_t>(high), above, 32})) [[unlikely]] return false;
  if ((flags & 1) && !lines.push_back({0, static_cast<uint8_t>(bits.take(prefix_bits)), 0, kOob})) [[unlikely]] return false;
  return s.table.build(lines.view());
}

bool Decoder::symbol_dictionary(Segment& s) {
  ByteReader in(s.data);
  const uint32_t flags = in.be16();
  const bool huffman = flags & 1, refine = flags & 2, reuse = flags & 0x100, keep = flags & 0x200;
  s.form = flags >> 10 & 3;
  s.refinement_form = flags >> 12 & 1;
  if (!huffman) read_adaptive(in, s.form == 0 ? 4 : 1, &s.adaptive);
  if (refine && s.refinement_form == 0) read_adaptive(in, 2, &s.refinement_adaptive);
  const uint32_t exported = in.be32(), fresh = in.be32();
  if (!in.ok() || fresh > kMaxSymbols || exported > 2 * kMaxSymbols) return false;
  uint32_t custom = 0;
  const uint32_t which_dh = flags >> 2 & 3, which_dw = flags >> 4 & 3;
  const HuffmanTable *dh = nullptr, *dw = nullptr, *sizes = nullptr, *instances = nullptr;
  if (huffman) {
    dh = which_dh == 0 ? table(4) : which_dh == 1 ? table(5) : next_custom(s, &custom);
    dw = which_dw == 0 ? table(2) : which_dw == 1 ? table(3) : next_custom(s, &custom);
    sizes = flags & 0x40 ? next_custom(s, &custom) : table(1);
    instances = flags & 0x80 ? next_custom(s, &custom) : table(1);
    if (!dh || !dw || !sizes || !instances) return false;
  }
  List<Symbol> all(allocator_);   // those that came in, then the new ones
  if (!gather_symbols(s, &all)) [[unlikely]] return false;
  const uint64_t incoming = all.count();
  if (incoming + fresh > 2 * kMaxSymbols) return false;
  if (!s.generic.resize(kGenericContexts) || !s.refinement.resize(kRefinementContexts)) [[unlikely]] return false;
  if (reuse)
    for (uint64_t i = s.references.count(); i-- > 0;) {
      const Segment* r = find(s.references[i]);
      if (!r || r->type != 0 || r->generic.count() != kGenericContexts) continue;
      (void)s.generic.view().copy_from(ArrayView<const uint8_t>(r->generic.view()));
      (void)s.refinement.view().copy_from(ArrayView<const uint8_t>(r->refinement.view()));
      break;
    }

  const ConstByteView body = s.data.dropped(in.position());
  BitReader bits{body};
  MqDecoder mq;
  if (!huffman) mq = MqDecoder(body);
  struct Contexts {
    explicit Contexts(allocators::IAllocator& allocator) : text(allocator) {}
    IntegerContexts dh, dw, ex, ai;
    TextContexts text;
  };
  UniquePointer<Contexts> c = UniquePointer<Contexts>::make(allocator_, allocator_);
  const uint32_t code_length = bits_for(incoming + fresh) > 1 || !huffman ? bits_for(incoming + fresh) : 1;
  if (!c || !c->text.id.resize(uint64_t{2} << code_length)) [[unlikely]] return false;
  bool bad = false;
  const auto number = [&](const HuffmanTable* t, IntegerContexts& contexts) { return huffman ? t->decode(bits, &bad) : decode_integer(mq, contexts); };

  // For text made of symbols inside a symbol: the codes of the symbols are their numbers.
  TextParameters inner;
  HuffmanTable ids(allocator_);
  if (refine) {
    inner.huffman = huffman;
    inner.refine = true;
    inner.code_length = code_length;
    inner.refinement_form = s.refinement_form;
    inner.refinement_adaptive = s.refinement_adaptive;
    if (huffman) {
      inner.fs = table(6);
      inner.ds = table(8);
      inner.dt = table(11);
      inner.rdw = inner.rdh = inner.rdx = inner.rdy = table(15);
      inner.rsize = table(1);
      List<HuffmanLine> lines(allocator_);
      for (uint64_t i = 0; i < incoming + fresh; ++i)
        if (!lines.push_back({static_cast<int32_t>(i), static_cast<uint8_t>(code_length), 0})) [[unlikely]] return false;
      if (!ids.build(lines.view()) || !inner.fs || !inner.ds || !inner.dt || !inner.rdw || !inner.rsize) [[unlikely]] return false;
      inner.ids = &ids;
    }
  }

  int64_t height = 0;
  List<uint32_t> widths(allocator_);
  while (all.count() < incoming + fresh) {
    const int32_t more = number(dh, c->dh);
    if (bad || more == kOutOfBand || (huffman ? bits.at_end() : mq.overrun() > kOverrun)) return false;
    height += more;
    if (height < 0 || height > 65535) return false;
    int64_t width = 0, total = 0;
    widths.clear();
    for (;;) {
      const int32_t wider = number(dw, c->dw);
      if (bad) return false;
      if (wider == kOutOfBand) break;
      if (all.count() + widths.count() >= incoming + fresh) return false;
      width += wider;
      if (width < 0 || width > 65535) return false;
      total += width;
      if (huffman && !refine) {
        if (!widths.push_back(static_cast<uint32_t>(width))) [[unlikely]] return false;
        continue;
      }
      Symbol symbol = make_plane(static_cast<uint64_t>(width), static_cast<uint64_t>(height), 0);
      if (!symbol) return false;
      if (!refine) {
        decode_generic(mq, s.generic.view(), s.form, false, s.adaptive, nullptr, symbol.get());
      } else {
        const int32_t parts = number(instances, c->ai);
        if (bad || parts == kOutOfBand || parts < 1) return false;
        if (parts > 1) {
          inner.instances = static_cast<uint32_t>(parts);
          if (!decode_text(allocator_, inner, all.view(), &mq, &bits, &c->text, s.refinement.view(), symbol.get())) return false;
        } else {
          const uint32_t id = huffman ? bits.take(code_length) : decode_id(mq, c->text.id, code_length);
          const int32_t dx = number(inner.rdx, c->text.rdx), dy = number(inner.rdy, c->text.rdy);
          if (bad || id >= all.count() || !all[id] || dx == kOutOfBand || dy == kOutOfBand) return false;
          if (huffman) {
            const int32_t size = inner.rsize->decode(bits, &bad);
            if (bad || size < 0 || size == kOutOfBand) return false;
            bits.align();
            MqDecoder own(bits.rest().at_most(static_cast<uint64_t>(size)));
            decode_refinement(own, s.refinement.view(), s.refinement_form, false, s.refinement_adaptive, *all[id], dx, dy, symbol.get());
            bits.at += static_cast<uint64_t>(size) * 8;
          } else {
            decode_refinement(mq, s.refinement.view(), s.refinement_form, false, s.refinement_adaptive, *all[id], dx, dy, symbol.get());
          }
        }
      }
      if (!all.push_back(symbol)) [[unlikely]] return false;
    }
    if (huffman && !refine && widths.count() != 0) {   // all symbols of one height in one picture
      const int32_t size = sizes->decode(bits, &bad);
      if (bad || size < 0 || size == kOutOfBand) return false;
      bits.align();
      const Symbol together = make_plane(static_cast<uint64_t>(total), static_cast<uint64_t>(height), 0);
      if (!together) return false;
      if (size == 0) {
        for (uint32_t y = 0; y < together->height; ++y) {
          for (uint8_t& p : together->row(y)) p = static_cast<uint8_t>(bits.bit());
          bits.align();
          if (bits.at_end()) return false;
        }
      } else {
        uint64_t used = 0;
        if (!decode_mmr(allocator_, bits.rest().at_most(static_cast<uint64_t>(size)), together.get(), &used)) [[unlikely]] return false;
        bits.at += static_cast<uint64_t>(size) * 8;
      }
      int64_t x = 0;
      for (const uint32_t w : widths) {
        const Symbol symbol = make_plane(w, static_cast<uint64_t>(height), 0);
        if (!symbol) return false;
        put(*symbol, *together, -x, 0, Combine::Replace);
        x += w;
        if (!all.push_back(symbol)) [[unlikely]] return false;
      }
    }
  }
  // Which of them others may use.
  bool out = false;
  uint64_t at = 0;
  while (at < all.count()) {
    const int32_t run = huffman ? table(1) ? table(1)->decode(bits, &bad) : kOutOfBand : decode_integer(mq, c->ex);
    if (bad || run < 0 || run == kOutOfBand || static_cast<uint64_t>(run) > all.count() - at || (huffman ? bits.at_end() : mq.overrun() > kOverrun)) return false;
    for (int32_t i = 0; i < run; ++i, ++at)
      if (out && !s.symbols.push_back(all[at])) [[unlikely]] return false;
    out = !out;
  }
  if (!keep) {
    s.generic.clear();
    s.refinement.clear();
  }
  return true;
}

bool Decoder::text_region(Segment& s) {
  ByteReader in(s.data);
  Region r;
  if (!read_region(in, &r)) return false;
  const uint32_t flags = in.be16();
  TextParameters p;
  p.huffman = flags & 1;
  p.refine = flags & 2;
  p.strips_log = flags >> 2 & 3;
  p.strips = 1u << p.strips_log;
  p.corner = flags >> 4 & 3;
  p.transposed = flags & 0x40;
  p.combine = static_cast<Combine>(flags >> 7 & 3);
  p.fill = flags >> 9 & 1;
  p.offset = static_cast<int32_t>(flags >> 10 & 31);
  if (p.offset > 15) p.offset -= 32;
  p.refinement_form = flags >> 15 & 1;
  const uint32_t tables = p.huffman ? in.be16() : 0;
  if (p.refine && p.refinement_form == 0) read_adaptive(in, 2, &p.refinement_adaptive);
  p.instances = in.be32();
  if (!in.ok()) return false;
  List<Symbol> symbols(allocator_);
  if (!gather_symbols(s, &symbols)) [[unlikely]] return false;
  if (symbols.count() > 2 * kMaxSymbols) return false;
  p.code_length = bits_for(symbols.count());
  BitReader bits{s.data.dropped(in.position())};
  HuffmanTable ids(allocator_);
  if (p.huffman) {
    uint32_t custom = 0;
    const auto choose = [&](uint32_t shift, uint32_t a, uint32_t b, uint32_t c) {
      const uint32_t which = tables >> shift & 3;
      return which == 0 ? table(a) : which == 1 ? table(b) : which == 2 && c ? table(c) : next_custom(s, &custom);
    };
    p.fs = choose(0, 6, 7, 0);
    p.ds = choose(2, 8, 9, 10);
    p.dt = choose(4, 11, 12, 13);
    p.rdw = choose(6, 14, 15, 0);
    p.rdh = choose(8, 14, 15, 0);
    p.rdx = choose(10, 14, 15, 0);
    p.rdy = choose(12, 14, 15, 0);
    p.rsize = tables >> 14 & 1 ? next_custom(s, &custom) : table(1);
    if (!p.fs || !p.ds || !p.dt || !p.rdw || !p.rdh || !p.rdx || !p.rdy || !p.rsize) return false;
    // The codes of the symbols (7.4.3.1.7): their lengths, themselves coded.
    List<HuffmanLine> lines(allocator_);
    for (int32_t i = 0; i < 35; ++i)
      if (!lines.push_back({i, static_cast<uint8_t>(bits.take(4)), 0})) [[unlikely]] return false;
    HuffmanTable lengths(allocator_);
    if (!lengths.build(lines.view())) [[unlikely]] return false;
    lines.clear();
    bool bad = false;
    uint8_t before = 0;
    while (lines.count() < symbols.count()) {
      const int32_t code = lengths.decode(bits, &bad);
      if (bad || bits.at_end()) return false;
      uint32_t run = 1;
      uint8_t length = static_cast<uint8_t>(code);
      if (code == 32) run = bits.take(2) + 3, length = before;
      else if (code == 33) run = bits.take(3) + 3, length = 0;
      else if (code == 34) run = bits.take(7) + 11, length = 0;
      for (uint32_t i = 0; i < run && lines.count() < symbols.count(); ++i)
        if (!lines.push_back({static_cast<int32_t>(lines.count()), length, 0})) [[unlikely]] return false;
      before = length;
    }
    bits.align();
    if (!ids.build(lines.view())) [[unlikely]] return false;
    p.ids = &ids;
  }
  const Symbol plane = make_plane(r.width, r.height, p.fill);
  UniquePointer<TextContexts> contexts = UniquePointer<TextContexts>::make(allocator_, allocator_);
  if (!plane || !contexts || !contexts->id.resize(uint64_t{2} << p.code_length) || !s.refinement.resize(kRefinementContexts)) [[unlikely]] return false;
  MqDecoder mq;
  if (!p.huffman) mq = MqDecoder(bits.data);
  (void)decode_text(allocator_, p, symbols.view(), &mq, &bits, contexts.get(), s.refinement.view(), plane.get());   // (what came before the damage is shown)
  s.refinement.clear();
  return finish_region(s, r, plane, s.type != 4);
}

bool Decoder::pattern_dictionary(Segment& s) {
  ByteReader in(s.data);
  const uint32_t flags = in.u8(), w = in.u8(), h = in.u8(), largest = in.be32();
  if (!in.ok() || w == 0 || h == 0 || largest >= kMaxSymbols) return false;
  const ConstByteView body = s.data.dropped(in.position());
  const Symbol all = make_plane((uint64_t{largest} + 1) * w, h, 0);
  if (!all) return false;
  if (flags & 1) {
    uint64_t used = 0;
    if (!decode_mmr(allocator_, body, all.get(), &used)) [[unlikely]] return false;
  } else {
    Adaptive a;
    a.x[0] = static_cast<int8_t>(-static_cast<int32_t>(w));
    a.y[0] = 0;
    if (!s.generic.resize(kGenericContexts)) [[unlikely]] return false;
    MqDecoder mq(body);
    decode_generic(mq, s.generic.view(), flags >> 1 & 3, false, a, nullptr, all.get());
    s.generic.clear();
  }
  for (uint32_t i = 0; i <= largest; ++i) {
    const Symbol pattern = make_plane(w, h, 0);
    if (!pattern || !s.symbols.push_back(pattern)) [[unlikely]] return false;
    put(*pattern, *all, -int64_t{i} * w, 0, Combine::Replace);
  }
  return true;
}

bool Decoder::halftone_region(Segment& s) {
  ByteReader in(s.data);
  Region r;
  if (!read_region(in, &r)) return false;
  const uint32_t flags = in.u8(), gw = in.be32(), gh = in.be32();
  const int64_t gx = static_cast<int32_t>(in.be32()), gy = static_cast<int32_t>(in.be32());
  const int64_t rx = in.be16(), ry = in.be16();
  if (!in.ok()) return false;
  const bool mmr = flags & 1;
  const uint32_t form = flags >> 1 & 3, how = flags >> 4 & 7;
  ArrayView<const Symbol> patterns;
  for (const uint32_t number : s.references)
    if (const Segment* d = find(number); d && d->type == 16) patterns = d->symbols.view();
  if (patterns.empty()) return false;
  const uint32_t pw = patterns[0]->width, ph = patterns[0]->height;
  const Symbol plane = make_plane(r.width, r.height, flags >> 7);
  Symbol skip, above, now;
  List<uint32_t> values(allocator_);
  if (!plane || uint64_t{gw} * gh > kMaxImagePixels / 4 || !values.resize(uint64_t{gw} * gh)) return false;
  const auto place = [&](uint32_t m, uint32_t n, int64_t* x, int64_t* y) {
    *x = (gx + int64_t{m} * ry + int64_t{n} * rx) >> 8;
    *y = (gy + int64_t{m} * rx - int64_t{n} * ry) >> 8;
  };
  if (flags & 8) {
    skip = make_plane(gw, gh, 0);
    if (!skip) return false;
    for (uint32_t m = 0; m < gh; ++m)
      for (uint32_t n = 0; n < gw; ++n) {
        int64_t x, y;
        place(m, n, &x, &y);
        skip->row(m)[n] = x + pw <= 0 || x >= r.width || y + ph <= 0 || y >= r.height;
      }
  }
  // The number of the pattern at each place, a bit of all of them at a time, as a Gray code (annex C.5).
  ConstByteView body = s.data.dropped(in.position());
  Adaptive a;
  a.x[0] = form <= 1 ? 3 : 2;
  if (!s.generic.resize(kGenericContexts)) [[unlikely]] return false;
  MqDecoder mq;
  if (!mmr) mq = MqDecoder(body);
  for (uint32_t bit = bits_for(patterns.size()); bit-- > 0;) {
    now = make_plane(gw, gh, 0);
    if (!now) return false;
    if (mmr) {
      uint64_t used = 0;
      if (!decode_mmr(allocator_, body, now.get(), &used)) [[unlikely]] return false;
      body = body.dropped(used);
    } else {
      decode_generic(mq, s.generic.view(), form, false, a, skip.get(), now.get());
    }
    if (above) put(*now, *above, 0, 0, Combine::Xor);
    for (uint64_t i = 0; i < values.count(); ++i) values[i] |= uint32_t{now->pixels[i]} << bit;
    above = now;
  }
  s.generic.clear();
  for (uint32_t m = 0; m < gh; ++m)
    for (uint32_t n = 0; n < gw; ++n) {
      int64_t x, y;
      place(m, n, &x, &y);
      const uint32_t v = values[uint64_t{m} * gw + n];
      put(*plane, *patterns[v < patterns.size() ? v : patterns.size() - 1], x, y, how <= 4 ? static_cast<Combine>(how) : Combine::Or);
    }
  return finish_region(s, r, plane, s.type != 20);
}

bool Decoder::generic_region(Segment& s) {
  ByteReader in(s.data);
  Region r;
  if (!read_region(in, &r)) return false;
  const uint32_t flags = in.u8(), form = flags >> 1 & 3;
  Adaptive a;
  if (!(flags & 1)) read_adaptive(in, form == 0 ? 4 : 1, &a);
  if (!in.ok()) return false;
  const ConstByteView body = s.data.dropped(in.position());
  // (a page without a height of its own may say more rows than there are)
  const uint32_t height = r.height > page_.height && r.y == 0 ? page_.height : r.height;
  const Symbol plane = make_plane(r.width, height, 0);
  if (!plane) return false;
  if (flags & 1) {
    uint64_t used = 0;
    if (!decode_mmr(allocator_, body, plane.get(), &used)) [[unlikely]] return false;
  } else {
    if (!s.generic.resize(kGenericContexts)) [[unlikely]] return false;
    MqDecoder mq(body);
    decode_generic(mq, s.generic.view(), form, flags & 8, a, nullptr, plane.get());
    s.generic.clear();
  }
  return finish_region(s, r, plane, s.type != 36);
}

bool Decoder::refinement_region(Segment& s) {
  ByteReader in(s.data);
  Region r;
  if (!read_region(in, &r)) return false;
  const uint32_t flags = in.u8();
  Adaptive a;
  if (!(flags & 1)) read_adaptive(in, 2, &a);
  if (!in.ok()) return false;
  Symbol from;
  for (const uint32_t number : s.references)
    if (const Segment* d = find(number); d && d->plane) from = d->plane;
  if (!from) {   // the page itself, where the region is
    from = make_plane(r.width, r.height, 0);
    if (!from) return false;
    put(*from, page_, -int64_t{r.x}, -int64_t{r.y}, Combine::Replace);
  }
  const Symbol plane = make_plane(r.width, r.height, 0);
  if (!plane || !s.refinement.resize(kRefinementContexts)) return false;
  MqDecoder mq(s.data.dropped(in.position()));
  decode_refinement(mq, s.refinement.view(), flags & 1, flags & 2, a, *from, 0, 0, plane.get());
  s.refinement.clear();
  return finish_region(s, r, plane, s.type != 40);
}

void Decoder::read(ConstByteView data) {
  uint64_t at = 0;
  // (PDF leaves out the file header, but some files have it all the same)
  if (data.size() >= 13 && data[0] == 0x97 && data[1] == 'J' && data[2] == 'B' && data[3] == '2') at = data[8] & 2 ? 9 : 13;
  while (at < data.size()) {
    ByteReader in(data.dropped(at));
    UniquePointer<Segment> s = UniquePointer<Segment>::make(allocator_, allocator_);
    if (!s) [[unlikely]] return;
    s->number = in.be32();
    const uint32_t flags = in.u8();
    s->type = flags & 63;
    uint32_t count = in.u8() >> 5;
    if (count == 7) {
      (void)in.seek(in.position() - 1);
      count = in.be32() & 0x1FFFFFFF;
      (void)in.skip((uint64_t{count} + 8) / 8);
    }
    if (!in.ok() || count > in.remaining()) return;
    for (uint32_t i = 0; i < count; ++i)
      if (!s->references.push_back(s->number <= 256 ? in.u8() : s->number <= 65536 ? in.be16() : in.be32())) [[unlikely]] return;
    (void)in.skip(flags & 0x40 ? 4 : 1);
    uint64_t length = in.be32();
    if (!in.ok()) return;
    at += in.position();
    const ConstByteView rest = data.dropped(at);
    if (length == 0xFFFFFFFF) {   // a generic region whose end has to be looked for (7.2.7)
      const bool mmr = rest.size() > 17 && (rest[17] & 1);
      uint64_t end = 18;
      while (end + 1 < rest.size() && !(mmr ? rest[end] == 0 && rest[end + 1] == 0 : rest[end] == 0xFF && rest[end + 1] == 0xAC)) ++end;
      length = end + 6;
    }
    s->data = rest.at_most(length);
    at += s->data.size();
    bool ok = true;
    switch (s->type) {
      case 0: ok = symbol_dictionary(*s); break;
      case 4: case 6: case 7: ok = text_region(*s); break;
      case 16: ok = pattern_dictionary(*s); break;
      case 20: case 22: case 23: ok = halftone_region(*s); break;
      case 36: case 38: case 39: ok = generic_region(*s); break;
      case 40: case 42: case 43: ok = refinement_region(*s); break;
      case 48: page_information(*s); break;
      case 53: ok = custom_table(*s); break;
      case 51: return;
      default: break;   // ends of pages and stripes, profiles, colours, comments
    }
    (void)ok;   // a segment that cannot be read leaves its part of the page empty
    if (!segments_.push_back(static_cast<UniquePointer<Segment>&&>(s))) [[unlikely]] return;
  }
}

}  // namespace

bool decode_jbig2(allocators::IAllocator& allocator, ConstByteView globals, ConstByteView data, uint32_t width, uint32_t height, ByteBuffer* out) {
  Plane page(allocator);
  if (!page.reset(width, height, 0)) [[unlikely]] return false;
  UniquePointer<Decoder> decoder = UniquePointer<Decoder>::make(allocator, allocator, page);
  if (!decoder) [[unlikely]] return false;
  decoder->read(globals);
  decoder->read(data);
  const uint64_t stride = (uint64_t{width} + 7) / 8;
  out->clear();
  if (!out->put_zeros(stride * height)) [[unlikely]] return false;
  const ByteView bytes = out->writable_view();
  for (uint32_t y = 0; y < height; ++y) {
    const ArrayView<const uint8_t> row = page.row(y);
    const ByteView to = bytes.subview(y * stride, stride);
    for (uint32_t x = 0; x < width; ++x) to[x / 8] |= static_cast<uint8_t>(row[x] << (7 - x % 8));
  }
  return true;
}

}  // namespace document::pdf
