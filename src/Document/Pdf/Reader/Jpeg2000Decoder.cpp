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

namespace document::pdf {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr uint32_t kMaxLevels = 32;
constexpr uint64_t kMaxPrecincts = 1u << 22;   // of one tile
constexpr uint32_t kMaxComponents = 64;

uint32_t ceil_shift(uint64_t v, uint32_t n) { return n >= 33 ? (v != 0) : static_cast<uint32_t>((v + (uint64_t{1} << n) - 1) >> n); }
uint32_t ceil_divide(uint64_t v, uint64_t by) { return static_cast<uint32_t>((v + by - 1) / by); }
uint32_t floor_log2(uint32_t v) { return 31 - static_cast<uint32_t>(__builtin_clz(v | 1)); }

// ---- What the headers say

struct ComponentSize {
  uint8_t bits = 8;
  bool is_signed = false;
  uint32_t dx = 1, dy = 1;
};

enum BlockStyle : uint8_t { kBypass = 1, kReset = 2, kTerminateAll = 4, kCausal = 8, kSegmentSymbols = 32, kHighThroughput = 64 };

struct Coding {
  uint8_t levels = 0, block_width = 6, block_height = 6, style = 0;   // sizes as powers of two
  bool reversible = true, own = false;
  uint8_t precincts[kMaxLevels + 1] = {};   // per resolution: width in the low four bits, height in the high ones
};
struct Quantization {
  uint8_t style = 0, guard = 0, roi_shift = 0;
  bool own = false;
  uint8_t exponent[3 * kMaxLevels + 1] = {};
  uint16_t mantissa[3 * kMaxLevels + 1] = {};
};
struct Progression {
  uint32_t first_resolution = 0, first_component = 0, layers = 0, end_resolution = 0, end_component = 0;
  uint8_t order = 0;
};

struct Parameters {
  explicit Parameters(allocators::IAllocator& allocator) : coding(allocator), quantization(allocator), changes(allocator) {}
  List<Coding> coding;               // per component
  List<Quantization> quantization;
  List<Progression> changes;
  uint8_t order = 0;
  uint32_t layers = 1;
  bool mix = false;                  // the first three components are mixed
  [[nodiscard]] bool assign(const Parameters& from) {
    coding.clear();
    quantization.clear();
    changes.clear();
    order = from.order;
    layers = from.layers;
    mix = from.mix;
    if (!coding.append(from.coding.view()) || !quantization.append(from.quantization.view()) || !changes.append(from.changes.view())) [[unlikely]] return false;
    for (Coding& c : coding) c.own = false;
    for (Quantization& q : quantization) q.own = false;
    return true;
  }
};

struct TilePart {
  uint32_t tile = 0, next = kNone;
  ConstByteView header, data, packed_headers;
};

// ---- What a tile is made of

struct TagNode {
  uint16_t value = 0xFFFF, low = 0;
};
struct Chunk {   // a piece of a code block's data
  ConstByteView data;
  uint32_t next = kNone;
  uint16_t passes = 0;
  bool starts = false;   // a new codeword segment
};
struct Block {
  uint32_t x0, y0, x1, y1;            // in the subband
  uint32_t first = kNone, last = kNone;
  uint16_t passes = 0, zero_planes = 0, segment_passes = 0;
  uint8_t length_bits = 3;
  bool included = false;
};
struct PrecinctBand {
  uint32_t blocks = kNone, wide = 0, high = 0;   // the first in the tile's list
  uint32_t inclusion = 0, planes = 0;            // the first nodes of the tag trees
};
struct Precinct {
  PrecinctBand bands[3];
  uint32_t layers = 0;     // how many were read
  bool made = false;
};
struct Band {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  uint8_t orientation = 0;   // bit 0: high across, bit 1: high down
  uint8_t planes = 0;        // magnitude bits
  float step = 1;
};
struct Resolution {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  uint8_t precinct_width = 15, precinct_height = 15, block_width = 6, block_height = 6, bands = 1;
  uint32_t wide = 0, high = 0;       // in precincts
  uint32_t precincts = 0;            // the first in the tile's list
  Band band[3];
};
struct TileComponent {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  uint32_t resolutions = 0;          // the first in the tile's list
  uint32_t levels = 0;
};

// The bits of packet headers: after a byte of ones comes a byte with seven.
class HeaderBits {
 public:
  explicit HeaderBits(ConstByteView data) : data_(data) {}
  uint32_t bit() {
    if (left_ == 0) {
      const bool stuffed = last_ == 0xFF;
      last_ = position_ < data_.size() ? data_[position_] : 0;
      ended_ |= position_ >= data_.size();
      ++position_;
      left_ = stuffed ? 7 : 8;
    }
    return last_ >> --left_ & 1;
  }
  uint32_t bits(uint32_t n) {
    uint32_t v = 0;
    while (n-- > 0) v = v << 1 | bit();
    return v;
  }
  uint64_t finish() {
    if (last_ == 0xFF) ++position_;
    return position_ < data_.size() ? position_ : data_.size();
  }
  bool ended() const { return ended_; }

 private:
  ConstByteView data_;
  uint64_t position_ = 0;
  uint32_t last_ = 0, left_ = 0;
  bool ended_ = false;
};

// ---- Code blocks (annex D)

enum Flag : uint16_t {
  kNE = 1, kSE = 2, kSW = 4, kNW = 8, kN = 0x10, kE = 0x20, kS = 0x40, kW = 0x80, kAround = 0xFF,
  kNegN = 0x100, kNegE = 0x200, kNegS = 0x400, kNegW = 0x800,
  kSignificant = 0x1000, kRefined = 0x2000, kVisited = 0x4000
};
constexpr uint16_t kBelow = kSE | kS | kSW | kNegS;

struct ContextTables {
  uint8_t zero[4][256] = {};   // by orientation and significant neighbours
  uint8_t sign[256] = {};      // by kN..kW and kNegN..kNegW: the context, and in bit 7 whether the sign is turned round
  constexpr ContextTables() {
    for (uint32_t o = 0; o < 4; ++o)
      for (uint32_t f = 0; f < 256; ++f) {
        uint32_t h = (f & kE ? 1 : 0) + (f & kW ? 1 : 0), v = (f & kN ? 1 : 0) + (f & kS ? 1 : 0);
        const uint32_t d = (f & kNE ? 1 : 0) + (f & kSE ? 1 : 0) + (f & kSW ? 1 : 0) + (f & kNW ? 1 : 0);
        uint32_t c = 0;
        if (o == 3) {
          const uint32_t s = h + v;
          c = d >= 3 ? 8 : d == 2 ? (s >= 1 ? 7 : 6) : d == 1 ? (s >= 2 ? 5 : 3 + s) : (s >= 2 ? 2 : s);
        } else {
          if (o == 1) {
            const uint32_t t = h;
            h = v;
            v = t;
          }
          c = h == 2 ? 8 : h == 1 ? (v >= 1 ? 7 : d >= 1 ? 6 : 5) : v == 2 ? 4 : v == 1 ? 3 : d >= 2 ? 2 : d;
        }
        zero[o][f] = static_cast<uint8_t>(c);
      }
    for (uint32_t f = 0; f < 256; ++f) {
      const auto one = [&](uint32_t there, uint32_t negative) { return f & there ? (f & negative ? -1 : 1) : 0; };
      int32_t v = one(1, 16) + one(4, 64), h = one(2, 32) + one(8, 128);
      v = v > 1 ? 1 : v < -1 ? -1 : v;
      h = h > 1 ? 1 : h < -1 ? -1 : h;
      const bool turned = h < 0 || (h == 0 && v < 0);
      if (turned) {
        h = -h;
        v = -v;
      }
      sign[f] = static_cast<uint8_t>((h == 1 ? 12 + v : 9 + v) | (turned ? 0x80 : 0));
    }
  }
};
constexpr ContextTables kContexts;

class BlockDecoder {
 public:
  explicit BlockDecoder(allocators::IAllocator& allocator) : flags_(allocator), magnitudes_(allocator), segment_(allocator) {}
  // `planes`: the magnitude bits of the subband. The magnitudes have one bit after the point.
  [[nodiscard]] bool decode(const Block& block, const List<Chunk>& chunks, uint8_t style, uint32_t orientation, uint32_t planes);
  uint32_t magnitude(uint32_t x, uint32_t y) const { return magnitudes_[uint64_t{y} * width_ + x]; }
  bool negative(uint32_t x, uint32_t y) const { return negative_at(at(x, y)); }

 private:
  uint64_t at(uint32_t x, uint32_t y) const { return uint64_t{y + 1} * stride_ + x + 1; }
  // The sign is with the neighbours: the one to the right keeps it.
  bool negative_at(uint64_t i) const { return flags_[i + 1] & kNegW; }
  void set_significant(uint64_t i, bool negative) {
    const ArrayView<uint16_t> f = flags_.view();
    f[i] |= kSignificant;
    f[i - stride_ - 1] |= kSE;
    f[i - stride_] |= static_cast<uint16_t>(kS | (negative ? kNegS : 0));
    f[i - stride_ + 1] |= kSW;
    f[i - 1] |= static_cast<uint16_t>(kE | (negative ? kNegE : 0));
    f[i + 1] |= static_cast<uint16_t>(kW | (negative ? kNegW : 0));
    f[i + stride_ - 1] |= kNE;
    f[i + stride_] |= static_cast<uint16_t>(kN | (negative ? kNegN : 0));
    f[i + stride_ + 1] |= kNW;
  }
  void reset_contexts() {
    for (MqDecoder::Context& c : contexts_) c = 0;
    contexts_[0] = 4 << 1;
    contexts_[17] = 3 << 1;
    contexts_[18] = 46 << 1;
  }
  bool sign(uint16_t f) {
    const uint8_t s = kContexts.sign[(f >> 4 & 15) | (f >> 4 & 0xF0)];
    return mq_.decode(contexts_[s & 0x7F]) != static_cast<uint32_t>(s >> 7);
  }
  uint32_t raw_bit() {
    if (raw_left_ == 0) {
      const bool stuffed = raw_last_ == 0xFF;
      raw_last_ = raw_at_ < segment_.size() ? segment_.view()[raw_at_++] : 0xFF;
      raw_left_ = stuffed ? 7 : 8;
    }
    return raw_last_ >> --raw_left_ & 1;
  }
  // A neighbour below the stripe does not count where the coder could not know it.
  uint16_t seen(uint64_t i, uint32_t row) const { return causal_ && row == 3 ? flags_[i] & static_cast<uint16_t>(~kBelow) : flags_[i]; }
  void significance_pass(uint32_t plane, bool raw);
  void refinement_pass(uint32_t plane, bool raw);
  void cleanup_pass(uint32_t plane);

  List<uint16_t> flags_;
  List<uint32_t> magnitudes_;
  ByteBuffer segment_;
  MqDecoder mq_;
  MqDecoder::Context contexts_[19] = {};
  uint32_t width_ = 0, height_ = 0, stride_ = 0, orientation_ = 0;
  uint64_t raw_at_ = 0;
  uint32_t raw_last_ = 0, raw_left_ = 0;
  bool causal_ = false;
};

void BlockDecoder::significance_pass(uint32_t plane, bool raw) {
  for (uint32_t top = 0; top < height_; top += 4)
    for (uint32_t x = 0; x < width_; ++x)
      for (uint32_t y = top; y < top + 4 && y < height_; ++y) {
        const uint64_t i = at(x, y);
        const uint16_t f = seen(i, y & 3);
        if ((f & kSignificant) || !(f & kAround)) continue;
        if (raw ? raw_bit() : mq_.decode(contexts_[kContexts.zero[orientation_][f & kAround]])) {
          const bool negative = raw ? raw_bit() != 0 : sign(f);
          magnitudes_[uint64_t{y} * width_ + x] = 3u << plane;
          set_significant(i, negative);
        }
        flags_[i] |= kVisited;
      }
}

void BlockDecoder::refinement_pass(uint32_t plane, bool raw) {
  for (uint32_t top = 0; top < height_; top += 4)
    for (uint32_t x = 0; x < width_; ++x)
      for (uint32_t y = top; y < top + 4 && y < height_; ++y) {
        const uint64_t i = at(x, y);
        const uint16_t f = seen(i, y & 3);
        if ((f & (kSignificant | kVisited)) != kSignificant) continue;
        const uint32_t bit = raw ? raw_bit() : mq_.decode(contexts_[f & kRefined ? 16 : f & kAround ? 15 : 14]);
        uint32_t& m = magnitudes_[uint64_t{y} * width_ + x];
        m = bit ? m + (1u << plane) : m - (1u << plane);
        flags_[i] |= kRefined;
      }
}

void BlockDecoder::cleanup_pass(uint32_t plane) {
  for (uint32_t top = 0; top < height_; top += 4)
    for (uint32_t x = 0; x < width_; ++x) {
      uint32_t y = top;
      bool known = false;   // the first one is known to be significant
      if (top + 4 <= height_) {
        uint32_t any = 0;
        for (uint32_t k = 0; k < 4; ++k) any |= seen(at(x, top + k), k);
        if (!(any & (kSignificant | kVisited | kAround))) {
          if (!mq_.decode(contexts_[17])) continue;
          const uint32_t high = mq_.decode(contexts_[18]);
          y += high << 1 | mq_.decode(contexts_[18]);
          known = true;
        }
      }
      for (; y < top + 4 && y < height_; ++y) {
        const uint64_t i = at(x, y);
        const uint16_t f = seen(i, y & 3);
        if (f & (kSignificant | kVisited)) continue;
        if (known || mq_.decode(contexts_[kContexts.zero[orientation_][f & kAround]])) {
          const bool negative = sign(f);
          magnitudes_[uint64_t{y} * width_ + x] = 3u << plane;
          set_significant(i, negative);
        }
        known = false;
      }
    }
  for (uint16_t& f : flags_.view()) f &= static_cast<uint16_t>(~kVisited);
}

bool BlockDecoder::decode(const Block& block, const List<Chunk>& chunks, uint8_t style, uint32_t orientation, uint32_t planes) {
  width_ = block.x1 - block.x0;
  height_ = block.y1 - block.y0;
  stride_ = width_ + 2;
  orientation_ = orientation;
  causal_ = style & kCausal;
  flags_.clear();
  magnitudes_.clear();
  if (!flags_.resize(uint64_t{stride_} * (height_ + 2)) || !magnitudes_.resize(uint64_t{width_} * height_)) [[unlikely]] return false;
  if (planes <= block.zero_planes || planes - block.zero_planes > 31) return true;   // (nothing that fits)
  int32_t plane = static_cast<int32_t>(planes - block.zero_planes) - 1;
  reset_contexts();
  uint32_t pass = 0;
  uint32_t c = block.first;
  while (c != kNone && plane >= 0) {
    segment_.clear();
    uint32_t passes = 0;
    do {
      const Chunk& chunk = chunks[c];
      if (!segment_.append(chunk.data)) [[unlikely]] return false;
      passes += chunk.passes;
      c = chunk.next;
    } while (c != kNone && !chunks[c].starts);
    mq_ = MqDecoder(segment_.view());
    raw_at_ = raw_last_ = raw_left_ = 0;
    for (uint32_t i = 0; i < passes && plane >= 0; ++i, ++pass) {
      const uint32_t kind = (pass + 2) % 3;
      const bool raw = (style & kBypass) && pass >= 10 && kind != 2;
      if (kind == 0) significance_pass(static_cast<uint32_t>(plane), raw);
      else if (kind == 1) refinement_pass(static_cast<uint32_t>(plane), raw);
      else cleanup_pass(static_cast<uint32_t>(plane));
      if (kind == 2) {
        if (style & kSegmentSymbols)
          for (uint32_t k = 0; k < 4; ++k) (void)mq_.decode(contexts_[18]);
        --plane;
      }
      if (style & kReset) reset_contexts();
    }
  }
  return true;
}

// ---- Wavelets (annex F)

constexpr uint32_t kLanes = 16;   // columns that are worked on together

// x[i] += f(the one before, the one after) for every second i; `n` is at least 2. `lanes` values belong to each i.
template <typename T, typename F>
void lift(ArrayView<T> line, uint32_t n, uint32_t first, uint32_t lanes, F f) {
  for (uint32_t i = first; i < n; i += 2) {
    const uint32_t before = i == 0 ? 1 : i - 1, after = i + 1 < n ? i + 1 : i - 1;   // (mirrored at the ends)
    const ArrayView<T> x = line.subview(uint64_t{i} * lanes, lanes), a = line.subview(uint64_t{before} * lanes, lanes), b = line.subview(uint64_t{after} * lanes, lanes);
    for (uint32_t k = 0; k < lanes; ++k) x[k] = f(x[k], a[k], b[k]);
  }
}

// `odd`: the line begins with a high sample.
void synthesize(ArrayView<int32_t> line, uint32_t n, uint32_t odd, uint32_t lanes) {
  if (n == 1) {
    if (odd)
      for (int32_t& v : line) v /= 2;
    return;
  }
  // (as unsigned numbers: damaged data may overflow)
  const auto add = [](int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)); };
  lift(line, n, odd, lanes, [&](int32_t x, int32_t a, int32_t b) { return add(x, -(add(add(a, b), 2) >> 2)); });
  lift(line, n, odd ^ 1, lanes, [&](int32_t x, int32_t a, int32_t b) { return add(x, add(a, b) >> 1); });
}
void synthesize(ArrayView<float> line, uint32_t n, uint32_t odd, uint32_t lanes) {
  if (n == 1) {
    if (odd)
      for (float& v : line) v *= 0.5f;
    return;
  }
  constexpr float kK = 1.230174104914001f, kAlpha = -1.586134342059924f, kBeta = -0.052980118572961f, kGamma = 0.882911075530934f, kDelta = 0.443506852043971f;
  for (uint32_t i = 0; i < n; ++i) {
    const float by = (i + odd) % 2 == 0 ? kK : 1 / kK;
    for (float& v : line.subview(uint64_t{i} * lanes, lanes)) v *= by;
  }
  lift(line, n, odd, lanes, [](float x, float a, float b) { return x - kDelta * (a + b); });
  lift(line, n, odd ^ 1, lanes, [](float x, float a, float b) { return x - kGamma * (a + b); });
  lift(line, n, odd, lanes, [](float x, float a, float b) { return x - kBeta * (a + b); });
  lift(line, n, odd ^ 1, lanes, [](float x, float a, float b) { return x - kAlpha * (a + b); });
}

// From one resolution to the next finer one, `r`: in `data` its low part is at the top left, and the three others around it.
template <typename T>
void synthesize_level(ArrayView<T> data, uint64_t stride, const Resolution& r, const Resolution& low, ArrayView<T> line) {
  const uint32_t w = r.x1 - r.x0, h = r.y1 - r.y0, lw = low.x1 - low.x0, lh = low.y1 - low.y0;
  if (w == 0 || h == 0) return;
  const uint32_t ox = r.x0 & 1, oy = r.y0 & 1;
  for (uint32_t y = 0; y < h; ++y) {
    const ArrayView<T> row = data.subview(y * stride, w);
    for (uint32_t i = 0; i < lw; ++i) line[2 * uint64_t{i} + ox] = row[i];
    for (uint32_t i = 0; i < w - lw; ++i) line[2 * uint64_t{i} + (ox ^ 1)] = row[lw + i];
    synthesize(line.first(w), w, ox, 1);
    (void)row.copy_from(ArrayView<const T>(line.first(w)));
  }
  for (uint32_t x = 0; x < w; x += kLanes) {
    const uint32_t lanes = w - x < kLanes ? w - x : kLanes;
    for (uint32_t i = 0; i < h; ++i) {
      const uint32_t to = i < lh ? 2 * i + oy : 2 * (i - lh) + (oy ^ 1);
      (void)line.subview(uint64_t{to} * lanes, lanes).copy_from(ArrayView<const T>(data.subview(i * stride + x, lanes)));
    }
    synthesize(line.first(uint64_t{h} * lanes), h, oy, lanes);
    for (uint32_t i = 0; i < h; ++i) (void)data.subview(i * stride + x, lanes).copy_from(ArrayView<const T>(line.subview(uint64_t{i} * lanes, lanes)));
  }
}

// ---- The codestream

struct Palette {
  explicit Palette(allocators::IAllocator& allocator) : values(allocator) {}
  uint32_t entries = 0, columns = 0;
  List<uint8_t> values;         // row by row, 8 bits each
  uint32_t channels = 0;        // what /cmap makes of it
  struct Map {
    uint16_t component = 0;
    bool through = false;
    uint8_t column = 0;
  } map[kMaxComponents];
};

class Decoder {
 public:
  Decoder(allocators::IAllocator& allocator, Jpeg2000Image& out)
      : allocator_(allocator), out_(out), sizes_(allocator), main_(allocator), tile_parameters_(allocator), parts_(allocator), first_part_(allocator), packed_(allocator), packed_ends_(allocator),
        tile_packed_(allocator), components_(allocator), resolutions_(allocator), precincts_(allocator), blocks_(allocator), nodes_(allocator), chunks_(allocator), lengths_(allocator), whole_(allocator), real_(allocator),
        starts_(allocator), line_whole_(allocator), line_real_(allocator), block_decoder_(allocator), raw_(allocator) {}
  // `wide`: the samples are numbers of palette entries and are kept as they are.
  [[nodiscard]] bool decode(ConstByteView data, uint32_t reduce, bool wide);
  uint32_t components() const { return static_cast<uint32_t>(sizes_.count()); }
  uint32_t bits(uint32_t component) const { return sizes_[component].bits; }
  ArrayView<const uint16_t> raw() const { return raw_.view(); }

 private:
  bool read_size(ConstByteView segment);
  bool read_marker(uint32_t marker, ConstByteView segment, Parameters* p);
  bool read_coding(ByteReader& in, bool precincts, Coding* c);
  bool read_quantization(ByteReader& in, Quantization* q);
  bool read_parts(ConstByteView data);
  bool read_packed(ConstByteView data);
  uint32_t component_index(ByteReader& in) const { return sizes_.count() < 257 ? in.u8() : in.be16(); }
  bool read_tile_header(ConstByteView header, Parameters* p, ByteBuffer* packed);

  bool decode_tile(uint32_t index);
  bool lay_out(uint32_t index);
  void read_packets(uint32_t index);
  bool run(const Progression& p);
  bool run_positions(uint32_t c0, uint32_t c1, uint32_t r0, uint32_t r1, uint32_t layers);
  // False when there is no more data.
  bool packet(uint32_t component, uint32_t resolution, uint64_t precinct, uint32_t layer);
  bool make_precinct(const Resolution& r, uint64_t index, Precinct* p);
  bool tag(uint32_t tree, uint32_t wide, uint32_t high, uint32_t x, uint32_t y, uint32_t limit, HeaderBits& bits);
  const Resolution& shown(uint32_t component) const { return resolutions_[components_[component].resolutions + components_[component].levels - reduce_]; }
  template <typename T>
  bool reconstruct(uint32_t component, List<T>& samples, List<T>& line);
  void unmix();
  void store(uint32_t component);

  allocators::IAllocator& allocator_;
  Jpeg2000Image& out_;
  uint32_t x0_ = 0, y0_ = 0, x1_ = 0, y1_ = 0, tile_x_ = 0, tile_y_ = 0, tile_width_ = 0, tile_height_ = 0, tiles_wide_ = 0, tiles_high_ = 0, reduce_ = 0;
  List<ComponentSize> sizes_;
  Parameters main_, tile_parameters_;
  List<TilePart> parts_;
  List<uint32_t> first_part_;          // of each tile
  ByteBuffer packed_;                  // packet headers that stand in the main header, and where those of each tile-part end
  List<uint64_t> packed_ends_;
  ByteBuffer tile_packed_;
  bool wide_ = false;

  // The tile at hand.
  uint32_t tile_x0_ = 0, tile_y0_ = 0, tile_x1_ = 0, tile_y1_ = 0;
  List<TileComponent> components_;
  List<Resolution> resolutions_;
  List<Precinct> precincts_;
  List<Block> blocks_;
  List<TagNode> nodes_;
  List<Chunk> chunks_;
  List<uint32_t> lengths_;             // of the data of each
  ConstByteView body_, headers_;       // what is left of this tile-part's data, and of headers that stand apart
  uint32_t part_ = kNone;
  bool apart_ = false, damaged_ = false, own_changes_ = false;
  List<int32_t> whole_;                // the samples of all components, one after the other; those of 9-7 wavelets in the other one
  List<float> real_;
  List<uint64_t> starts_;              // where each component begins
  List<int32_t> line_whole_;
  List<float> line_real_;
  BlockDecoder block_decoder_;
  List<uint16_t> raw_;
};

bool Decoder::read_size(ConstByteView segment) {
  ByteReader in(segment);
  (void)in.skip(2);
  x1_ = in.be32();
  y1_ = in.be32();
  x0_ = in.be32();
  y0_ = in.be32();
  tile_width_ = in.be32();
  tile_height_ = in.be32();
  tile_x_ = in.be32();
  tile_y_ = in.be32();
  const uint32_t count = in.be16();
  if (!in.ok() || count == 0 || count > kMaxComponents || x1_ <= x0_ || y1_ <= y0_ || tile_width_ == 0 || tile_height_ == 0 || tile_x_ > x0_ || tile_y_ > y0_ ||
      uint64_t{tile_x_} + tile_width_ <= x0_ || uint64_t{tile_y_} + tile_height_ <= y0_ || x1_ > 0x7FFFFFFF || y1_ > 0x7FFFFFFF)
    return false;
  for (uint32_t i = 0; i < count; ++i) {
    ComponentSize c;
    const uint32_t depth = in.u8();
    c.bits = static_cast<uint8_t>((depth & 0x7F) + 1);
    c.is_signed = depth & 0x80;
    c.dx = in.u8();
    c.dy = in.u8();
    if (!in.ok() || c.dx == 0 || c.dy == 0 || c.bits > 31) return false;
    if (!sizes_.push_back(c)) [[unlikely]] return false;
  }
  const uint64_t wide = (uint64_t{x1_} - tile_x_ + tile_width_ - 1) / tile_width_, high = (uint64_t{y1_} - tile_y_ + tile_height_ - 1) / tile_height_;
  if (wide * high > 65535) return false;
  tiles_wide_ = static_cast<uint32_t>(wide);
  tiles_high_ = static_cast<uint32_t>(high);
  if (!main_.coding.resize(count) || !main_.quantization.resize(count) || !first_part_.resize(wide * high)) [[unlikely]] return false;
  first_part_.view().fill(kNone);
  return true;
}

bool Decoder::read_coding(ByteReader& in, bool precincts, Coding* c) {
  c->levels = in.u8();
  c->block_width = static_cast<uint8_t>((in.u8() & 15) + 2);
  c->block_height = static_cast<uint8_t>((in.u8() & 15) + 2);
  c->style = in.u8();
  c->reversible = in.u8() == 1;
  for (uint8_t& p : c->precincts) p = 0xFF;
  // (high-throughput blocks, Part 15, are not among what PDF allows)
  if (!in.ok() || c->levels > kMaxLevels || c->block_width > 10 || c->block_height > 10 || c->block_width + c->block_height > 12 || (c->style & kHighThroughput)) return false;
  if (precincts)
    for (uint32_t r = 0; r <= c->levels; ++r) {
      c->precincts[r] = in.u8();
      if (r > 0 && ((c->precincts[r] & 15) == 0 || c->precincts[r] >> 4 == 0)) return false;
    }
  return in.ok();
}

bool Decoder::read_quantization(ByteReader& in, Quantization* q) {
  const uint32_t style = in.u8();
  q->style = style & 31;
  q->guard = static_cast<uint8_t>(style >> 5);
  if (!in.ok() || q->style > 2) return false;
  uint32_t n = 0;
  for (; n < 3 * kMaxLevels + 1 && in.remaining() >= (q->style == 0 ? 1u : 2u); ++n) {
    const uint32_t v = q->style == 0 ? in.u8() << 8 : in.be16();
    q->exponent[n] = static_cast<uint8_t>(v >> 11);
    q->mantissa[n] = v & 0x7FF;
    if (q->style == 1) break;
  }
  if (q->style == 1)   // the others follow from the first
    for (uint32_t i = 1; i < 3 * kMaxLevels + 1; ++i) {
      const uint32_t down = (i - 1) / 3;
      q->exponent[i] = static_cast<uint8_t>(q->exponent[0] > down ? q->exponent[0] - down : 0);
      q->mantissa[i] = q->mantissa[0];
    }
  return true;
}

// The markers that both the main header and those of tiles may have.
bool Decoder::read_marker(uint32_t marker, ConstByteView segment, Parameters* p) {
  ByteReader in(segment);
  const uint32_t count = components();
  switch (marker) {
    case 0xFF52: {   // COD
      const uint32_t style = in.u8();
      p->order = in.u8();
      p->layers = in.be16();
      p->mix = in.u8() != 0;
      Coding c;
      if (!read_coding(in, style & 1, &c) || p->layers == 0 || p->order > 4) return false;
      for (Coding& to : p->coding)
        if (!to.own) to = c;
      return true;
    }
    case 0xFF53: {   // COC
      const uint32_t i = component_index(in), style = in.u8();
      Coding c;
      if (!read_coding(in, style & 1, &c) || i >= count) return false;
      c.own = true;
      p->coding[i] = c;
      return true;
    }
    case 0xFF5C: {   // QCD
      Quantization q;
      if (!read_quantization(in, &q)) return false;
      for (Quantization& to : p->quantization) {
        if (to.own) continue;
        q.roi_shift = to.roi_shift;
        to = q;
      }
      return true;
    }
    case 0xFF5D: {   // QCC
      const uint32_t i = component_index(in);
      Quantization q;
      if (!read_quantization(in, &q) || i >= count) return false;
      q.own = true;
      q.roi_shift = p->quantization[i].roi_shift;
      p->quantization[i] = q;
      return true;
    }
    case 0xFF5E: {   // RGN
      const uint32_t i = component_index(in);
      (void)in.u8();
      const uint32_t shift = in.u8();
      if (!in.ok() || i >= count) return false;
      p->quantization[i].roi_shift = static_cast<uint8_t>(shift > 63 ? 63 : shift);
      return true;
    }
    case 0xFF5F: {   // POC
      const uint64_t each = count < 257 ? 7 : 9;
      while (in.remaining() >= each) {
        Progression c;
        c.first_resolution = in.u8();
        c.first_component = component_index(in);
        c.layers = in.be16();
        c.end_resolution = in.u8();
        c.end_component = component_index(in);
        if (count < 257 && c.end_component == 0) c.end_component = 256;
        c.order = in.u8();
        if (c.order > 4) return false;
        if (!p->changes.push_back(c)) [[unlikely]] return false;
      }
      return true;
    }
    default: return true;   // lengths, registration, comments: of no use here
  }
}

// PPM: the headers of every tile-part's packets, each with their length before them.
bool Decoder::read_packed(ConstByteView data) {
  uint64_t at = 0;
  while (data.size() - at >= 4) {
    ByteReader in(data.dropped(at));
    const uint64_t n = in.be32(), left = data.size() - at - 4;
    if (!packed_.append(data.subview(at + 4, n < left ? n : left)) || !packed_ends_.push_back(packed_.size())) [[unlikely]] return false;
    at += 4 + (n < left ? n : left);
  }
  return true;
}

bool Decoder::read_parts(ConstByteView data) {
  ByteReader in(data);
  if (in.be16() != 0xFF4F) return false;
  struct Piece {
    uint32_t order;
    ConstByteView data;
  };
  List<Piece> pieces(allocator_);
  bool sized = false, coded = false, quantized = false;
  while (in.ok()) {
    const uint32_t marker = in.be16();
    if (!in.ok()) break;
    if (marker == 0xFFD9) break;
    if (marker == 0xFF90) {   // a tile-part
      if (!sized || !coded || !quantized) return false;
      const uint64_t start = in.position() - 2;
      (void)in.be16();
      const uint32_t tile = in.be16();
      uint64_t length = in.be32();
      (void)in.be16();
      if (!in.ok()) break;
      if (length == 0 || length > data.size() - start) length = data.size() - start;
      const ConstByteView whole = data.subview(start, length);
      // Its header goes as far as SOD.
      uint64_t at = 12;
      bool found = false;
      while (whole.size() - at >= 2) {
        const uint32_t m = uint32_t{whole[at]} << 8 | whole[at + 1];
        if (m == 0xFF93) {
          found = true;
          break;
        }
        if (whole.size() - at < 4 || m < 0xFF00) break;
        const uint64_t n = uint64_t{whole[at + 2]} << 8 | whole[at + 3];
        if (n < 2 || n > whole.size() - at - 2) break;
        at += 2 + n;
      }
      if (found && tile < first_part_.count()) {
        TilePart part;
        part.tile = tile;
        part.header = whole.subview(12, at - 12);
        part.data = whole.dropped(at + 2);
        if (!parts_.push_back(part)) [[unlikely]] return false;
      }
      if (!in.seek(start + (length < 14 ? 14 : length))) break;
      continue;
    }
    if (marker < 0xFF00) break;
    const uint64_t length = in.be16();
    if (!in.ok() || length < 2) break;
    const ConstByteView segment = in.take(length - 2);
    if (!in.ok()) break;
    if (marker == 0xFF51) {
      if (sized || !read_size(segment)) return false;
      sized = true;
    } else if (marker == 0xFF60) {
      if (segment.empty() || !pieces.push_back({segment[0], segment.dropped(1)})) return false;
    } else {
      if (!sized) return false;
      if (!read_marker(marker, segment, &main_)) return false;
      coded |= marker == 0xFF52;
      quantized |= marker == 0xFF5C;
    }
  }
  if (parts_.count() == 0) return false;
  if (pieces.count() != 0) {
    ByteBuffer all(allocator_);
    for (uint32_t order = 0; order < 256; ++order)
      for (const Piece& p : pieces)
        if (p.order == order && !all.append(p.data)) [[unlikely]] return false;
    if (!read_packed(all.view())) [[unlikely]] return false;
    uint64_t before = 0;
    for (uint64_t i = 0; i < parts_.count() && i < packed_ends_.count(); ++i) {
      parts_[i].packed_headers = packed_.view().subview(before, packed_ends_[i] - before);
      before = packed_ends_[i];
    }
  }
  // The parts of each tile in their order: linked from the last one on.
  for (uint64_t i = parts_.count(); i-- > 0;) {
    parts_[i].next = first_part_[parts_[i].tile];
    first_part_[parts_[i].tile] = static_cast<uint32_t>(i);
  }
  return true;
}

bool Decoder::read_tile_header(ConstByteView header, Parameters* p, ByteBuffer* packed) {
  ByteReader in(header);
  while (in.remaining() >= 4) {
    const uint32_t marker = in.be16();
    const ConstByteView segment = in.take(uint64_t{in.be16()} - 2);
    if (!in.ok()) return false;
    if (marker == 0xFF61) {   // PPT (in their order, as they have to be)
      if (!segment.empty() && packed && !packed->append(segment.dropped(1))) [[unlikely]] return false;
      continue;
    }
    if (marker == 0xFF5F && !own_changes_) {   // the first one of a tile replaces those of the main header; later parts add to it
      own_changes_ = true;
      p->changes.clear();
    }
    if (!read_marker(marker, segment, p)) return false;
  }
  return true;
}

bool Decoder::lay_out(uint32_t index) {
  const uint32_t p = index % tiles_wide_, q = index / tiles_wide_;
  const uint64_t left = tile_x_ + uint64_t{p} * tile_width_, top = tile_y_ + uint64_t{q} * tile_height_;
  tile_x0_ = static_cast<uint32_t>(left > x0_ ? left : x0_);
  tile_y0_ = static_cast<uint32_t>(top > y0_ ? top : y0_);
  tile_x1_ = static_cast<uint32_t>(left + tile_width_ < x1_ ? left + tile_width_ : x1_);
  tile_y1_ = static_cast<uint32_t>(top + tile_height_ < y1_ ? top + tile_height_ : y1_);
  components_.clear();
  resolutions_.clear();
  precincts_.clear();
  blocks_.clear();
  nodes_.clear();
  chunks_.clear();
  lengths_.clear();
  uint64_t precincts = 0;
  for (uint32_t c = 0; c < components(); ++c) {
    const ComponentSize& size = sizes_[c];
    const Coding& coding = tile_parameters_.coding[c];
    const Quantization& quantization = tile_parameters_.quantization[c];
    TileComponent t;
    t.x0 = ceil_divide(tile_x0_, size.dx);
    t.y0 = ceil_divide(tile_y0_, size.dy);
    t.x1 = ceil_divide(tile_x1_, size.dx);
    t.y1 = ceil_divide(tile_y1_, size.dy);
    t.levels = coding.levels;
    t.resolutions = static_cast<uint32_t>(resolutions_.count());
    for (uint32_t i = 0; i <= t.levels; ++i) {
      Resolution r;
      const uint32_t n = t.levels - i;
      r.x0 = ceil_shift(t.x0, n);
      r.y0 = ceil_shift(t.y0, n);
      r.x1 = ceil_shift(t.x1, n);
      r.y1 = ceil_shift(t.y1, n);
      r.precinct_width = coding.precincts[i] & 15;
      r.precinct_height = coding.precincts[i] >> 4;
      const uint32_t half = i > 0;
      const uint32_t pw = r.precinct_width - half, ph = r.precinct_height - half;
      r.block_width = static_cast<uint8_t>(coding.block_width < pw ? coding.block_width : pw);
      r.block_height = static_cast<uint8_t>(coding.block_height < ph ? coding.block_height : ph);
      r.wide = r.x1 > r.x0 ? ceil_shift(r.x1, r.precinct_width) - (r.x0 >> r.precinct_width) : 0;
      r.high = r.y1 > r.y0 ? ceil_shift(r.y1, r.precinct_height) - (r.y0 >> r.precinct_height) : 0;
      r.precincts = static_cast<uint32_t>(precincts);
      precincts += uint64_t{r.wide} * r.high;
      if (precincts > kMaxPrecincts) return false;
      r.bands = i == 0 ? 1 : 3;
      for (uint32_t b = 0; b < r.bands; ++b) {
        Band& band = r.band[b];
        band.orientation = static_cast<uint8_t>(i == 0 ? 0 : b + 1);   // HL, LH, HH
        const uint32_t nb = i == 0 ? n : n + 1;
        const auto edge = [&](uint32_t v, bool high) -> uint32_t {
          const uint64_t off = high ? uint64_t{1} << (nb - 1) : 0;
          return v > off ? ceil_shift(v - off, nb) : 0;
        };
        band.x0 = edge(t.x0, band.orientation & 1);
        band.x1 = edge(t.x1, band.orientation & 1);
        band.y0 = edge(t.y0, band.orientation & 2);
        band.y1 = edge(t.y1, band.orientation & 2);
        const uint32_t k = i == 0 ? 0 : 3 * (i - 1) + 1 + b;
        const uint32_t exponent = quantization.exponent[k], planes = quantization.guard + exponent;
        band.planes = static_cast<uint8_t>(planes == 0 ? 0 : planes - 1);
        const int32_t gain = band.orientation == 0 ? 0 : band.orientation == 3 ? 2 : 1;
        float step = 1 + static_cast<float>(quantization.mantissa[k]) / 2048;
        for (int32_t e = size.bits + gain - static_cast<int32_t>(exponent); e != 0; e += e > 0 ? -1 : 1) step = e > 0 ? step * 2 : step / 2;
        band.step = step;
      }
      if (!resolutions_.push_back(r)) [[unlikely]] return false;
    }
    if (!components_.push_back(t)) [[unlikely]] return false;
  }
  return precincts_.resize(precincts);
}

bool Decoder::make_precinct(const Resolution& r, uint64_t index, Precinct* p) {
  p->made = true;
  const uint32_t half = r.bands == 3;
  const uint32_t pw = r.precinct_width - half, ph = r.precinct_height - half;
  const uint64_t px = (r.x0 >> r.precinct_width) + index % r.wide, py = (r.y0 >> r.precinct_height) + index / r.wide;
  for (uint32_t b = 0; b < r.bands; ++b) {
    const Band& band = r.band[b];
    PrecinctBand& to = p->bands[b];
    uint64_t x0 = px << pw, y0 = py << ph, x1 = (px + 1) << pw, y1 = (py + 1) << ph;
    x0 = x0 > band.x0 ? x0 : band.x0;
    y0 = y0 > band.y0 ? y0 : band.y0;
    x1 = x1 < band.x1 ? x1 : band.x1;
    y1 = y1 < band.y1 ? y1 : band.y1;
    if (x0 >= x1 || y0 >= y1) continue;
    const uint64_t bx = x0 >> r.block_width, by = y0 >> r.block_height;
    to.wide = static_cast<uint32_t>(((x1 + (uint64_t{1} << r.block_width) - 1) >> r.block_width) - bx);
    to.high = static_cast<uint32_t>(((y1 + (uint64_t{1} << r.block_height) - 1) >> r.block_height) - by);
    to.blocks = static_cast<uint32_t>(blocks_.count());
    if (blocks_.count() + uint64_t{to.wide} * to.high > 1u << 26) return false;
    for (uint32_t j = 0; j < to.high; ++j)
      for (uint32_t i = 0; i < to.wide; ++i) {
        const uint64_t left = (bx + i) << r.block_width, top = (by + j) << r.block_height, right = left + (uint64_t{1} << r.block_width), bottom = top + (uint64_t{1} << r.block_height);
        Block block{};
        block.x0 = static_cast<uint32_t>(left > x0 ? left : x0);
        block.y0 = static_cast<uint32_t>(top > y0 ? top : y0);
        block.x1 = static_cast<uint32_t>(right < x1 ? right : x1);
        block.y1 = static_cast<uint32_t>(bottom < y1 ? bottom : y1);
        if (!blocks_.push_back(block)) [[unlikely]] return false;
      }
    uint64_t nodes = 0;
    for (uint32_t w = to.wide, h = to.high;; w = (w + 1) / 2, h = (h + 1) / 2) {
      nodes += uint64_t{w} * h;
      if (w == 1 && h == 1) break;
    }
    to.inclusion = static_cast<uint32_t>(nodes_.count());
    to.planes = static_cast<uint32_t>(nodes_.count() + nodes);
    if (!nodes_.resize(nodes_.count() + 2 * nodes)) [[unlikely]] return false;
  }
  return true;
}

// Tag trees (B.10.2): true if the value of the leaf is below `limit`.
bool Decoder::tag(uint32_t tree, uint32_t wide, uint32_t high, uint32_t x, uint32_t y, uint32_t limit, HeaderBits& bits) {
  uint32_t path[34];
  uint32_t n = 0;
  uint64_t base = tree;
  for (;; wide = (wide + 1) / 2, high = (high + 1) / 2, x /= 2, y /= 2) {
    path[n++] = static_cast<uint32_t>(base + uint64_t{y} * wide + x);
    base += uint64_t{wide} * high;
    if ((wide == 1 && high == 1) || n == 34) break;
  }
  uint32_t low = 0;
  while (n-- > 0) {
    TagNode& node = nodes_[path[n]];
    low = node.low > low ? node.low : low;
    while (low < limit && low < node.value) {
      if (bits.bit()) node.value = static_cast<uint16_t>(low);
      else ++low;
    }
    node.low = static_cast<uint16_t>(low);
  }
  return nodes_[path[0]].value < limit;
}

bool Decoder::packet(uint32_t component, uint32_t resolution, uint64_t precinct, uint32_t layer) {
  const Resolution& r = resolutions_[components_[component].resolutions + resolution];
  Precinct& p = precincts_[r.precincts + precinct];
  if (layer < p.layers) return true;   // it came in an earlier progression
  p.layers = layer + 1;
  // The next part of the tile when this one is used up.
  const bool by_part = packed_ends_.count() != 0;   // the headers that stand apart belong to parts
  while (by_part ? headers_.empty() : body_.empty()) {
    if (parts_[part_].next == kNone) {
      if (!by_part && apart_ && !headers_.empty()) break;   // (packets without data)
      return false;
    }
    part_ = parts_[part_].next;
    body_ = parts_[part_].data;
    if (by_part) headers_ = parts_[part_].packed_headers;
  }
  if (body_.size() >= 6 && body_[0] == 0xFF && body_[1] == 0x91) body_ = body_.dropped(6);   // SOP
  ConstByteView& source = apart_ ? headers_ : body_;
  HeaderBits bits(source);
  const uint8_t style = tile_parameters_.coding[component].style;
  const uint64_t first_chunk = chunks_.count();
  if (bits.bit()) {
    if (!p.made && !make_precinct(r, precinct, &p)) [[unlikely]] return false;
    for (uint32_t b = 0; b < r.bands; ++b) {
      const PrecinctBand& band = p.bands[b];
      for (uint32_t i = 0; i < band.wide * band.high; ++i) {
        Block& block = blocks_[band.blocks + i];
        const uint32_t x = i % band.wide, y = i / band.wide;
        if (block.included ? !bits.bit() : !tag(band.inclusion, band.wide, band.high, x, y, layer + 1, bits)) continue;
        if (!block.included) {
          uint32_t limit = 1;
          while (!tag(band.planes, band.wide, band.high, x, y, limit, bits)) {
            if (++limit > 80 || bits.ended()) return !(damaged_ = true);
          }
          block.zero_planes = static_cast<uint16_t>(limit - 1);
          block.included = true;
        }
        uint32_t passes = 1;
        if (bits.bit()) {
          passes = 2;
          if (bits.bit()) {
            passes = 3 + bits.bits(2);
            if (passes == 6) passes += bits.bits(5);
            if (passes == 37) passes += bits.bits(7);
          }
        }
        while (bits.bit())
          if (++block.length_bits > 32 || bits.ended()) return !(damaged_ = true);
        while (passes > 0) {
          // How many passes fit into this codeword segment.
          uint32_t room = 1000;
          if (style & kTerminateAll) room = 1;
          else if (style & kBypass) {
            const uint32_t start = block.passes - uint32_t{block.segment_passes};
            room = start < 10 ? 10 : (start - 10) % 3 == 0 ? 2 : 1;
          }
          if (block.segment_passes >= room) {
            block.segment_passes = 0;
            continue;
          }
          const uint32_t n = passes < room - block.segment_passes ? passes : room - block.segment_passes;
          const uint32_t width = block.length_bits + floor_log2(n);
          if (width > 32 || block.passes > 1000) return !(damaged_ = true);
          Chunk chunk;
          const uint64_t length = bits.bits(width);
          // (the data itself comes after all the headers)
          chunk.passes = static_cast<uint16_t>(n);
          chunk.starts = block.segment_passes == 0;
          chunk.next = kNone;
          const uint32_t index = static_cast<uint32_t>(chunks_.count());
          if (!chunks_.push_back(chunk) || !lengths_.push_back(static_cast<uint32_t>(length))) [[unlikely]] return false;
          if (block.last == kNone) block.first = index;
          else chunks_[block.last].next = index;
          block.last = index;
          block.segment_passes = static_cast<uint16_t>(block.segment_passes + n);
          block.passes = static_cast<uint16_t>(block.passes + n);
          passes -= n;
        }
        if (bits.ended()) return !(damaged_ = true);
      }
    }
  }
  source = source.dropped(bits.finish());
  if (source.size() >= 2 && source[0] == 0xFF && source[1] == 0x92) source = source.dropped(2);   // EPH
  for (uint64_t i = first_chunk; i < chunks_.count(); ++i) {
    const uint64_t length = lengths_[i];
    chunks_[i].data = body_.at_most(length);
    if (length > body_.size()) {   // cut off: what would follow is noise
      chunks_[i].passes = 0;
      for (uint64_t k = i + 1; k < chunks_.count(); ++k) chunks_[k].passes = 0;
      return !(damaged_ = true);
    }
    body_ = body_.dropped(length);
  }
  return true;
}

// All packets whose precincts begin at each position, from the top left to the bottom right.
bool Decoder::run_positions(uint32_t c0, uint32_t c1, uint32_t r0, uint32_t r1, uint32_t layers) {
  const auto next = [&](uint64_t v, bool down) {   // the next place where any precinct can begin
    uint64_t best = UINT64_MAX;
    for (uint32_t c = c0; c < c1; ++c) {
      const TileComponent& t = components_[c];
      for (uint32_t r = r0; r < r1 && r <= t.levels; ++r) {
        const Resolution& at = resolutions_[t.resolutions + r];
        const uint64_t step = uint64_t{down ? sizes_[c].dy : sizes_[c].dx} << ((down ? at.precinct_height : at.precinct_width) + t.levels - r);
        const uint64_t to = (v / step + 1) * step;
        best = to < best ? to : best;
      }
    }
    return best;
  };
  for (uint64_t y = tile_y0_; y < tile_y1_; y = next(y, true))
    for (uint64_t x = tile_x0_; x < tile_x1_; x = next(x, false))
      for (uint32_t c = c0; c < c1; ++c) {
        const TileComponent& t = components_[c];
        for (uint32_t r = r0; r < r1 && r <= t.levels; ++r) {
          const Resolution& at = resolutions_[t.resolutions + r];
          if (at.wide == 0 || at.high == 0) continue;
          const uint32_t n = t.levels - r;
          const uint64_t across = uint64_t{sizes_[c].dx} << n, down = uint64_t{sizes_[c].dy} << n;
          const auto begins = [n](uint64_t v, uint64_t step, uint64_t edge, uint32_t low, uint32_t size) {
            return v % (step << size) == 0 || (v == edge && ((uint64_t{low} << n) & ((uint64_t{1} << (size + n)) - 1)) != 0);
          };
          if (!begins(y, down, tile_y0_, at.y0, at.precinct_height) || !begins(x, across, tile_x0_, at.x0, at.precinct_width)) continue;
          const uint64_t px = (uint64_t{ceil_divide(x, across)} >> at.precinct_width) - (at.x0 >> at.precinct_width), py = (uint64_t{ceil_divide(y, down)} >> at.precinct_height) - (at.y0 >> at.precinct_height);
          if (px >= at.wide || py >= at.high) continue;
          for (uint32_t l = 0; l < layers; ++l)
            if (!packet(c, r, py * at.wide + px, l)) return false;
        }
      }
  return true;
}

bool Decoder::run(const Progression& p) {
  uint32_t most = 0;
  const uint32_t c1 = p.end_component < components() ? p.end_component : components(), layers = p.layers < tile_parameters_.layers ? p.layers : tile_parameters_.layers;
  for (const TileComponent& t : components_) most = t.levels + 1 > most ? t.levels + 1 : most;
  const uint32_t r0 = p.first_resolution, r1 = p.end_resolution < most ? p.end_resolution : most;
  const auto all_precincts = [&](uint32_t c, uint32_t r, uint32_t l) {
    const TileComponent& t = components_[c];
    if (r > t.levels) return true;
    const Resolution& at = resolutions_[t.resolutions + r];
    for (uint64_t k = 0; k < uint64_t{at.wide} * at.high; ++k)
      if (!packet(c, r, k, l)) return false;
    return true;
  };
  switch (p.order) {
    case 0:
      for (uint32_t l = 0; l < layers; ++l)
        for (uint32_t r = r0; r < r1; ++r)
          for (uint32_t c = p.first_component; c < c1; ++c)
            if (!all_precincts(c, r, l)) return false;
      return true;
    case 1:
      for (uint32_t r = r0; r < r1; ++r)
        for (uint32_t l = 0; l < layers; ++l)
          for (uint32_t c = p.first_component; c < c1; ++c)
            if (!all_precincts(c, r, l)) return false;
      return true;
    case 2:
      for (uint32_t r = r0; r < r1; ++r)
        if (!run_positions(p.first_component, c1, r, r + 1, layers)) return false;
      return true;
    case 3: return run_positions(p.first_component, c1, r0, r1, layers);
    default:
      for (uint32_t c = p.first_component; c < c1; ++c)
        if (!run_positions(c, c + 1, r0, r1, layers)) return false;
      return true;
  }
}

void Decoder::read_packets(uint32_t index) {
  part_ = first_part_[index];
  body_ = parts_[part_].data;
  apart_ = packed_ends_.count() != 0 || tile_packed_.size() != 0;
  headers_ = packed_ends_.count() != 0 ? parts_[part_].packed_headers : tile_packed_.view();
  damaged_ = false;
  if (tile_parameters_.changes.count() == 0) {
    (void)run({0, 0, tile_parameters_.layers, kMaxLevels + 1, kMaxComponents, tile_parameters_.order});
    return;
  }
  for (const Progression& p : tile_parameters_.changes)
    if (!run(p)) return;
}

// The samples of a component, at the end of `samples`.
template <typename T>
bool Decoder::reconstruct(uint32_t component, List<T>& samples, List<T>& line) {
  constexpr bool kWhole = __is_same(T, int32_t);
  const TileComponent& t = components_[component];
  const uint32_t top = t.levels - reduce_, roi = tile_parameters_.quantization[component].roi_shift;
  const uint8_t style = tile_parameters_.coding[component].style;
  const Resolution& last = resolutions_[t.resolutions + top];
  const uint64_t w = last.x1 - last.x0, h = last.y1 - last.y0, start = samples.count();
  if (!starts_.push_back(start) || !samples.resize(start + w * h)) [[unlikely]] return false;
  if (w == 0 || h == 0) return true;
  const ArrayView<T> all = samples.view().subview(start, w * h);
  const uint64_t longest = w > h * kLanes ? w : h * kLanes;
  if (line.count() < longest + 1 && !line.resize(longest + 1)) [[unlikely]] return false;
  for (uint32_t i = 0; i <= top; ++i) {
    const Resolution& r = resolutions_[t.resolutions + i];
    const Resolution none;
    const Resolution& low = i == 0 ? none : resolutions_[t.resolutions + i - 1];
    for (uint64_t k = 0; k < uint64_t{r.wide} * r.high; ++k) {
      const Precinct& p = precincts_[r.precincts + k];
      if (!p.made) continue;
      for (uint32_t b = 0; b < r.bands; ++b) {
        const Band& band = r.band[b];
        const uint64_t ox = band.orientation & 1 ? low.x1 - low.x0 : 0, oy = band.orientation & 2 ? low.y1 - low.y0 : 0;
        for (uint64_t n = 0; n < uint64_t{p.bands[b].wide} * p.bands[b].high; ++n) {
          const Block& block = blocks_[p.bands[b].blocks + n];
          if (block.first == kNone) continue;
          if (!block_decoder_.decode(block, chunks_, style, band.orientation, band.planes + roi)) [[unlikely]] return false;
          for (uint32_t y = block.y0; y < block.y1; ++y) {
            const ArrayView<T> row = all.subview((oy + y - band.y0) * w + ox + block.x0 - band.x0, block.x1 - block.x0);
            for (uint32_t x = 0; x < block.x1 - block.x0; ++x) {
              uint32_t m = block_decoder_.magnitude(x, y - block.y0);
              if (m == 0) continue;
              if (roi != 0 && roi < 31 && m >> 1 >> roi != 0) m >>= roi;
              T v;
              if constexpr (kWhole) v = static_cast<int32_t>(m >> 1);
              else v = static_cast<float>(m) * 0.5f * band.step;
              row[x] = block_decoder_.negative(x, y - block.y0) ? -v : v;
            }
          }
        }
      }
    }
    if (i > 0) synthesize_level(all, w, r, low, line.view());
  }
  return true;
}

// Annex G: the first three components were made less alike.
void Decoder::unmix() {
  if (!tile_parameters_.mix || components() < 3) return;
  const bool whole = tile_parameters_.coding[0].reversible;
  const uint64_t n = uint64_t{shown(0).x1 - shown(0).x0} * (shown(0).y1 - shown(0).y0);
  for (uint32_t c = 1; c < 3; ++c)
    if (tile_parameters_.coding[c].reversible != whole || uint64_t{shown(c).x1 - shown(c).x0} * (shown(c).y1 - shown(c).y0) != n) return;
  if (whole) {
    const ArrayView<int32_t> a = whole_.view().subview(starts_[0], n), b = whole_.view().subview(starts_[1], n), c = whole_.view().subview(starts_[2], n);
    for (uint64_t i = 0; i < n; ++i) {
      const uint32_t u = static_cast<uint32_t>(b[i]), v = static_cast<uint32_t>(c[i]);
      const uint32_t green = static_cast<uint32_t>(a[i]) - static_cast<uint32_t>(static_cast<int32_t>(u + v) >> 2);
      a[i] = static_cast<int32_t>(v + green);
      b[i] = static_cast<int32_t>(green);
      c[i] = static_cast<int32_t>(u + green);
    }
  } else {
    const ArrayView<float> a = real_.view().subview(starts_[0], n), b = real_.view().subview(starts_[1], n), c = real_.view().subview(starts_[2], n);
    for (uint64_t i = 0; i < n; ++i) {
      const float l = a[i], u = b[i], v = c[i];
      a[i] = l + 1.402f * v;
      b[i] = l - 0.344136f * u - 0.714136f * v;
      c[i] = l + 1.772f * u;
    }
  }
}

void Decoder::store(uint32_t component) {
  const Resolution& r = shown(component);
  const uint32_t w = r.x1 - r.x0, h = r.y1 - r.y0, bits = sizes_[component].bits, count = components();
  if (w == 0 || h == 0) return;
  const uint32_t left = ceil_shift(x0_, reduce_), top = ceil_shift(y0_, reduce_);
  const uint32_t x0 = ceil_shift(tile_x0_, reduce_), x1 = ceil_shift(tile_x1_, reduce_), y0 = ceil_shift(tile_y0_, reduce_), y1 = ceil_shift(tile_y1_, reduce_);
  const bool whole = tile_parameters_.coding[component].reversible;
  const int64_t middle = int64_t{1} << (bits - 1), most = (int64_t{1} << bits) - 1;
  const uint32_t kept = wide_ ? 16 : 8, down = bits > kept ? bits - kept : 0;
  const ArrayView<const int32_t> from = whole ? ArrayView<const int32_t>(whole_.view().subview(starts_[component], uint64_t{w} * h)) : ArrayView<const int32_t>();
  const ArrayView<const float> real = whole ? ArrayView<const float>() : ArrayView<const float>(real_.view().subview(starts_[component], uint64_t{w} * h));
  // Where a component has fewer samples, each stands for several pixels.
  const auto sample = [](uint32_t at, uint32_t by, uint32_t first, uint32_t size) {
    const uint32_t v = at / by;
    return v <= first ? 0 : v - first < size ? v - first : size - 1;
  };
  for (uint32_t y = y0; y < y1; ++y) {
    const uint64_t row = uint64_t{sample(y, sizes_[component].dy, r.y0, h)} * w;
    uint64_t to = (uint64_t{y - top} * out_.width + (x0 - left)) * count + component;
    for (uint32_t x = x0; x < x1; ++x, to += count) {
      const uint64_t at = row + sample(x, sizes_[component].dx, r.x0, w);
      int64_t v;
      if (whole) {
        v = from[at];
      } else {
        const float f = real[at];
        v = f > -1.0e9f && f < 1.0e9f ? static_cast<int64_t>(f + (f < 0 ? -0.5f : 0.5f)) : 0;
      }
      v += middle;
      v = v < 0 ? 0 : v > most ? most : v;
      if (wide_) raw_[to] = static_cast<uint16_t>(v >> down);
      else out_.samples[to] = static_cast<uint8_t>(bits < 8 ? (v * 255 + most / 2) / most : v >> down);
    }
  }
}

bool Decoder::decode_tile(uint32_t index) {
  own_changes_ = false;
  tile_packed_.clear();
  if (!tile_parameters_.assign(main_)) [[unlikely]] return false;
  for (uint32_t p = first_part_[index]; p != kNone; p = parts_[p].next)
    if (!read_tile_header(parts_[p].header, &tile_parameters_, &tile_packed_)) return true;   // a tile that cannot be read stays empty
  if (!lay_out(index)) return true;
  read_packets(index);
  whole_.clear();
  real_.clear();
  starts_.clear();
  for (uint32_t c = 0; c < components(); ++c)
    if (!(tile_parameters_.coding[c].reversible ? reconstruct(c, whole_, line_whole_) : reconstruct(c, real_, line_real_))) [[unlikely]] return false;
  unmix();
  for (uint32_t c = 0; c < components(); ++c) store(c);
  return true;
}

bool Decoder::decode(ConstByteView data, uint32_t reduce, bool wide) {
  wide_ = wide;
  if (!read_parts(data)) return false;
  // No more resolutions can be left out than every component of every tile has.
  for (const Coding& c : main_.coding) reduce = c.levels < reduce ? c.levels : reduce;
  for (uint64_t i = 0; reduce > 0 && i < first_part_.count(); ++i) {
    if (first_part_[i] == kNone || parts_[first_part_[i]].header.empty()) continue;
    if (!tile_parameters_.assign(main_)) [[unlikely]] return false;
    own_changes_ = false;
    if (!read_tile_header(parts_[first_part_[i]].header, &tile_parameters_, nullptr)) continue;
    for (const Coding& c : tile_parameters_.coding) reduce = c.levels < reduce ? c.levels : reduce;
  }
  reduce_ = reduce;
  out_.width = ceil_shift(x1_, reduce) - ceil_shift(x0_, reduce);
  out_.height = ceil_shift(y1_, reduce) - ceil_shift(y0_, reduce);
  out_.components = components();
  if (out_.width == 0 || out_.height == 0) return false;
  const uint64_t pixels = uint64_t{out_.width} * out_.height;
  if (pixels > kMaxImagePixels / components()) return false;
  if (wide ? !raw_.resize(pixels * components()) : !out_.samples.resize(pixels * components())) [[unlikely]] return false;
  if (!wide) out_.samples.view().fill(0x80);
  for (uint32_t i = 0; i < first_part_.count(); ++i)
    if (first_part_[i] != kNone && !decode_tile(i)) [[unlikely]] return false;
  return true;
}

// ---- The file around it (annex I)

struct Channel {
  uint16_t kind = 0, belongs = 0;   // 0 colour, 1 opacity, 2 opacity that the colours are multiplied with; which colour, from 1
  bool said = false;
};

struct Boxes {
  explicit Boxes(allocators::IAllocator& allocator) : palette(allocator) {}
  ConstByteView codestream;
  Palette palette;
  Channel channels[kMaxComponents];
  bool defined = false;
  Jpeg2000Image::Colors colors = Jpeg2000Image::Colors::Unknown;
};

bool read_palette(ConstByteView data, Palette* p) {
  ByteReader in(data);
  p->entries = in.be16();
  p->columns = in.u8();
  if (!in.ok() || p->entries == 0 || p->entries > 1024 || p->columns == 0 || p->columns > kMaxComponents) return false;
  uint8_t bits[kMaxComponents] = {};
  for (uint32_t i = 0; i < p->columns; ++i) bits[i] = static_cast<uint8_t>((in.u8() & 0x7F) + 1);
  p->values.clear();
  for (uint32_t i = 0; i < p->entries * p->columns; ++i) {
    const uint32_t b = bits[i % p->columns];
    uint64_t v = 0;
    for (uint32_t k = 0; k < (b + 7) / 8; ++k) v = v << 8 | in.u8();
    const uint64_t most = (uint64_t{1} << (b < 39 ? b : 38)) - 1;
    if (!p->values.push_back(static_cast<uint8_t>(b < 8 ? (v * 255 + most / 2) / most : v >> (b - 8)))) [[unlikely]] return false;
  }
  if (p->channels == 0) {   // until /cmap says otherwise
    p->channels = p->columns;
    for (uint32_t i = 0; i < p->columns; ++i) p->map[i] = {0, true, static_cast<uint8_t>(i)};
  }
  return in.ok();
}

void read_boxes(ConstByteView data, uint32_t depth, Boxes* out) {
  uint64_t at = 0;
  while (data.size() - at >= 8) {
    ByteReader in(data.dropped(at));
    uint64_t length = in.be32();
    const uint32_t type = in.be32();
    uint64_t header = 8;
    if (length == 1) {
      length = uint64_t{in.be32()} << 32;
      length |= in.be32();
      header = 16;
    }
    if (!in.ok()) return;
    if (length == 0 || length > data.size() - at) length = data.size() - at;
    if (length < header) return;
    const ConstByteView body = data.subview(at + header, length - header);
    at += length;
    switch (type) {
      case 0x6A703268:   // jp2h
        if (depth == 0) read_boxes(body, 1, out);
        break;
      case 0x6A703263:   // jp2c
        if (out->codestream.empty()) out->codestream = body;
        break;
      case 0x70636C72:   // pclr
        if (!read_palette(body, &out->palette)) out->palette.entries = 0;
        break;
      case 0x636D6170: {   // cmap
        ByteReader map(body);
        uint32_t n = 0;
        while (n < kMaxComponents && map.remaining() >= 4) {
          Palette::Map& m = out->palette.map[n++];
          m.component = map.be16();
          m.through = map.u8() == 1;
          m.column = map.u8();
        }
        if (n != 0) out->palette.channels = n;
        break;
      }
      case 0x63646566: {   // cdef
        ByteReader definitions(body);
        (void)definitions.be16();
        while (definitions.remaining() >= 6) {
          const uint32_t i = definitions.be16(), kind = definitions.be16(), belongs = definitions.be16();
          if (i < kMaxComponents) out->channels[i] = {static_cast<uint16_t>(kind), static_cast<uint16_t>(belongs), true};
          out->defined = true;
        }
        break;
      }
      case 0x636F6C72: {   // colr
        if (out->colors != Jpeg2000Image::Colors::Unknown || body.size() < 3) break;
        using Colors = Jpeg2000Image::Colors;
        uint32_t code = 0;
        if (body[0] == 1) {
          ByteReader c(body.dropped(3));
          code = c.be32();
          out->colors = code == 16 ? Colors::Rgb : code == 17 ? Colors::Gray : code == 18 ? Colors::Ycc : code == 12 ? Colors::Cmyk : Colors::Unknown;
        } else if (body.size() >= 3 + 20) {
          ByteReader c(body.dropped(3 + 16));   // an ICC profile says what it is for
          code = c.be32();
          out->colors = code == 0x52474220 ? Colors::Rgb : code == 0x47524159 ? Colors::Gray : code == 0x434D594B ? Colors::Cmyk : code == 0x59436272 ? Colors::Ycc : Colors::Unknown;
        }
        break;
      }
      default: break;
    }
  }
}

}  // namespace

bool decode_jpeg2000(allocators::IAllocator& allocator, ConstByteView data, uint32_t reduce, Jpeg2000Image* out) {
  Boxes boxes(allocator);
  if (data.size() >= 2 && data[0] == 0xFF && data[1] == 0x4F) boxes.codestream = data;
  else read_boxes(data, 0, &boxes);
  if (boxes.codestream.empty()) {
    uint64_t at = 0;
    while (at + 4 <= data.size() && !(data[at] == 0xFF && data[at + 1] == 0x4F && data[at + 2] == 0xFF && data[at + 3] == 0x51)) ++at;
    if (at + 4 > data.size()) return false;
    boxes.codestream = data.dropped(at);
  }
  const Palette& palette = boxes.palette;
  const bool indexed = palette.entries != 0 && palette.channels != 0;
  out->samples.clear();
  Decoder decoder(allocator, *out);
  if (!decoder.decode(boxes.codestream, indexed ? 0 : reduce, indexed)) return false;   // (numbers of colours must not be averaged)
  const uint64_t pixels = uint64_t{out->width} * out->height;
  uint32_t count = decoder.components();
  out->bits = decoder.bits(0);
  if (indexed) {
    const uint32_t from = count;
    count = palette.channels;
    out->bits = 8;
    if (pixels > kMaxImagePixels / count || !out->samples.resize(pixels * count)) [[unlikely]] return false;
    const ArrayView<const uint16_t> raw = decoder.raw();
    for (uint32_t c = 0; c < count; ++c) {
      const Palette::Map& m = palette.map[c];
      if (m.component >= from || (m.through && m.column >= palette.columns)) return false;
      const uint32_t bits = decoder.bits(m.component), most = (1u << (bits < 16 ? bits : 16)) - 1;
      for (uint64_t i = 0; i < pixels; ++i) {
        const uint32_t v = raw[i * from + m.component];
        out->samples[i * count + c] = m.through ? palette.values[uint64_t{v < palette.entries ? v : palette.entries - 1} * palette.columns + m.column] : static_cast<uint8_t>((v * 255 + most / 2) / most);
      }
    }
  }
  out->components = count;
  out->colors = boxes.colors;
  out->alpha = -1;
  if (!boxes.defined) return true;
  // The colours in their order, then the opacity; other channels are left out.
  uint32_t order[kMaxComponents] = {}, n = 0;
  bool plain = true;
  for (uint32_t wanted = 1; wanted <= count; ++wanted)
    for (uint32_t c = 0; c < count; ++c)
      if (boxes.channels[c].said && boxes.channels[c].kind == 0 && boxes.channels[c].belongs == wanted) {
        order[n++] = c;
        break;
      }
  if (n == 0)
    for (uint32_t c = 0; c < count; ++c)
      if (!boxes.channels[c].said || boxes.channels[c].kind == 0) order[n++] = c;
  if (n == 0) return true;
  for (uint32_t c = 0; c < count; ++c)
    if (boxes.channels[c].said && (boxes.channels[c].kind == 1 || boxes.channels[c].kind == 2) && n < count) {
      out->alpha = static_cast<int32_t>(n);
      out->alpha_multiplied = boxes.channels[c].kind == 2;
      order[n++] = c;
      break;
    }
  for (uint32_t i = 0; i < n; ++i) plain &= order[i] == i;
  if (plain && n == count) return true;
  const ArrayView<uint8_t> s = out->samples.view();
  for (uint64_t i = 0; i < pixels; ++i) {
    uint8_t pixel[kMaxComponents];
    for (uint32_t c = 0; c < n; ++c) pixel[c] = s[i * count + order[c]];
    for (uint32_t c = 0; c < n; ++c) s[i * n + c] = pixel[c];   // (never further on than what is still to be read)
  }
  out->components = n;
  return true;
}

}  // namespace document::pdf
