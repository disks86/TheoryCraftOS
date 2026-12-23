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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUWeights.hpp"

namespace hardware::ethos_u {

namespace {

constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
inline constexpr uint64_t kMostOrderedValues = uint64_t{1} << 28;   // 256 Mi values: far beyond any SHRAM-bound convolution

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------ records

uint64_t scale_table_bytes(Product product, uint32_t channels) {
  if (product == Product::U85) return align_up(channels, 16) * kScaleRecordBytes;
  return align_up(uint64_t{channels} * kScaleRecordBytes, 16);
}

bool encode_scale_records(Product product, ArrayView<const ScaleRecord> records, ByteBuffer& out) {
  const bool u85 = product == Product::U85;
  const int64_t bias_min = u85 ? INT32_MIN : -(int64_t{1} << 39);
  const int64_t bias_max = u85 ? INT32_MAX : (int64_t{1} << 39) - 1;
  for (const ScaleRecord& r : records) {
    const bool ok = r.bias >= bias_min && r.bias <= bias_max && r.shift <= 63 && (!u85 || r.multiplier < (1u << 31));
    if (!ok) [[unlikely]] return false;
  }
  if (records.size() > 0xFFFFFFFFu) [[unlikely]] return false;
  const uint64_t bytes = scale_table_bytes(product, static_cast<uint32_t>(records.size()));
  const uint64_t start = out.size();
  if (!out.put_zeros(bytes)) [[unlikely]] return false;
  ByteView table = out.writable_view().subview(start, bytes);
  uint64_t at = 0;
  for (const ScaleRecord& r : records) {
    const uint64_t bias = static_cast<uint64_t>(r.bias);
    const uint32_t bias_bytes = u85 ? 4 : 5;
    for (uint32_t i = 0; i < bias_bytes; ++i) table[at + i] = static_cast<uint8_t>(bias >> (8 * i));
    for (uint32_t i = 0; i < 4; ++i) table[at + bias_bytes + i] = static_cast<uint8_t>(r.multiplier >> (8 * i));
    table[at + bias_bytes + 4] = static_cast<uint8_t>(r.shift & 0x3F);
    at += kScaleRecordBytes;
  }
  return true;
}

// ----------------------------------------------------------------------------------------------------------------------------------- ordering

namespace {

struct OrderSource {
  const WeightShape& shape;
  ArrayView<const int16_t> values;
  uint32_t inputs;   // I of the OHWI source
  int16_t at(uint32_t o, uint32_t ky, uint32_t kx, uint32_t i) const {
    const uint64_t index = ((uint64_t{o} * shape.kernel_height + ky) * shape.kernel_width + kx) * inputs + i;
    return values[index];
  }
};

// Formats 2.1 (U55, U65).
bool order_u65(const WeightLayout& layout, const OrderSource& src, List<int16_t>& out) {
  const WeightShape& s = src.shape;
  const bool dw = layout.traversal == Traversal::Depthwise;
  const bool pk = layout.traversal == Traversal::PartKernel;
  const uint32_t ub = layout.ofm_ublock_depth;
  const uint32_t ibd = (pk || layout.ifm16) ? 16 : 32;
  const uint32_t round = dw ? 4 : pk ? (layout.ifm16 ? 2 : 4) : 1;
  const uint32_t O = s.ofm_depth, I = src.inputs;
  const uint32_t ifm_limit = dw ? 1 : I;
  const uint32_t step_x = 8 / s.dilation_x, step_y = 8 / s.dilation_y;
  const uint32_t iz_count = dw ? 1 : 8;
  for (uint32_t obz = 0; obz < O; obz += layout.ofm_block_depth) {
    const uint32_t ofm_in_block = min_u32(layout.ofm_block_depth, O - obz);
    for (uint32_t ibz = 0; ibz < ifm_limit; ibz += ibd) {
      const uint32_t ifm_blk = dw ? 8 : pk ? min_u32(ibd, I - ibz) : ibd;
      for (uint32_t sub_y = 0; sub_y < s.kernel_height; sub_y += step_y) {
        for (uint32_t sub_x = 0; sub_x < s.kernel_width; sub_x += step_x) {
          const uint32_t sub_w = min_u32(s.kernel_width - sub_x, step_x);
          const uint32_t sub_h = min_u32(s.kernel_height - sub_y, step_y);
          const uint32_t elements = static_cast<uint32_t>(align_up(uint64_t{sub_w} * sub_h, round));
          for (uint32_t ifm_outer = 0; ifm_outer < (pk ? ifm_blk : 1); ifm_outer += 8) {
            for (uint32_t ofm_ub = 0; ofm_ub < ofm_in_block; ofm_ub += ub) {
              for (uint32_t e = 0; e < elements; ++e) {
                const uint32_t kx = e % sub_w, ky = e / sub_w;
                for (uint32_t ifm_inner = 0; ifm_inner < (pk ? 1 : ifm_blk); ifm_inner += 8) {
                  for (uint32_t oz = 0; oz < ub; ++oz) {
                    const uint32_t o = obz + ofm_ub + oz;
                    for (uint32_t iz = 0; iz < iz_count; ++iz) {
                      const uint32_t i = ibz + ifm_outer + ifm_inner + iz;
                      const bool inside = o < O && i < I && ky < sub_h;
                      if (!out.push_back(inside ? src.at(o, sub_y + ky, sub_x + kx, i) : int16_t{0})) [[unlikely]] return false;
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
  }
  return true;
}

bool push_zeros(List<int16_t>& out, uint64_t count) {
  for (uint64_t k = 0; k < count; ++k) {
    if (!out.push_back(int16_t{0})) [[unlikely]] return false;
  }
  return true;
}

// Formats 2.2 (U85: one stream, interleave depth 4).
bool order_u85(const WeightLayout& layout, const OrderSource& src, List<int16_t>& out) {
  const WeightShape& s = src.shape;
  const bool dw = layout.traversal == Traversal::Depthwise;
  const bool pk = layout.traversal == Traversal::PartKernel;
  const uint32_t ub = layout.ofm_ublock_depth;
  const int64_t ibd = layout.ifm_block_depth;
  const uint32_t stride_x = pk ? s.stride_x : 1, stride_y = pk ? s.stride_y : 1;
  const uint32_t round = dw ? 10 : pk ? (layout.ifm16 ? 10 : 5) : 1;
  const uint32_t iud = dw ? 1 : (pk && layout.ifm16) ? 8 : static_cast<uint32_t>(ibd);
  const uint32_t step = dw ? 1 : 8;
  const uint32_t dw_pad = (!layout.ifm16 && layout.macs <= 256) ? 0 : layout.macs <= 512 ? 2 : 6;
  const uint32_t O = s.ofm_depth, I = src.inputs;
  const int64_t ifm_limit = dw ? 1 : I;
  const uint32_t step_x = 8 / s.dilation_x, step_y = 8 / s.dilation_y;
  int64_t dir = -ibd;
  int64_t ibz = 0;
  for (uint32_t obz = 0; obz < O; obz += layout.ofm_block_depth) {
    dir = -dir;
    const uint32_t ofm_in_block = min_u32(layout.ofm_block_depth, O - obz);
    int64_t last = ibz;
    for (int64_t z = ibz; z >= 0 && z < ifm_limit; z += dir) {
      last = z;
      const uint32_t ifm_blk = static_cast<uint32_t>(ibd < I - z ? ibd : I - z);
      for (uint32_t sub_x = 0; sub_x < s.kernel_width; sub_x += step_x) {
        for (uint32_t sub_y = 0; sub_y < s.kernel_height; sub_y += step_y) {
          const uint32_t sub_w = min_u32(s.kernel_width - sub_x, step_x);
          const uint32_t sub_h = min_u32(s.kernel_height - sub_y, step_y);
          for (uint32_t ifm_outer = 0; ifm_outer < (dw ? 1 : ifm_blk); ifm_outer += iud) {
            for (uint32_t ofm_outer = 0; ofm_outer < ofm_in_block; ofm_outer += ub) {
              int64_t remaining = static_cast<int64_t>(align_up(uint64_t{sub_w} * sub_h, round));
              for (uint32_t sy = 0; sy < stride_y; ++sy) {
                for (uint32_t sx = 0; sx < stride_x; ++sx) {
                  const uint32_t kh = sub_h > sy ? (sub_h - sy + stride_y - 1) / stride_y : 0;
                  const uint32_t kw = sub_w > sx ? (sub_w - sx + stride_x - 1) / stride_x : 0;
                  for (uint32_t ky = 0; ky < kh; ++ky) {
                    for (uint32_t kxp = 0; kxp < kw; ++kxp) {
                      const uint32_t kx = (ky % 2 == 0) ? kxp : kw - 1 - kxp;   // serpentine
                      --remaining;
                      const uint32_t wx = sub_x + sx + kx * stride_x, wy = sub_y + sy + ky * stride_y;
                      for (uint32_t ifm_inner = 0; ifm_inner < iud; ifm_inner += step) {
                        for (uint32_t oz_outer = 0; oz_outer < ub; oz_outer += 4) {
                          for (uint32_t oz_inner = 0; oz_inner < 4; ++oz_inner) {
                            const uint32_t o = obz + ofm_outer + oz_outer + oz_inner;
                            for (uint32_t iz = 0; iz < step; ++iz) {
                              const uint64_t i = static_cast<uint64_t>(z) + ifm_outer + ifm_inner + iz;
                              const bool inside = i < I && o < O;
                              if (!out.push_back(inside ? src.at(o, wy, wx, static_cast<uint32_t>(i)) : int16_t{0})) [[unlikely]] return false;
                            }
                          }
                        }
                      }
                      if (dw && remaining % round == 0 && !push_zeros(out, uint64_t{dw_pad} * ub)) [[unlikely]] return false;
                    }
                  }
                }
              }
              if (remaining > 0 && !push_zeros(out, (static_cast<uint64_t>(remaining) + (dw ? dw_pad : 0)) * iud * ub)) [[unlikely]] return false;
            }
          }
        }
      }
    }
    ibz = last;
  }
  return true;
}

}  // namespace

bool order_weights(const WeightLayout& layout, const WeightShape& shape, ArrayView<const int16_t> source, List<int16_t>& out) {
  const bool dw = layout.traversal == Traversal::Depthwise;
  const uint32_t inputs = dw ? 1 : shape.ifm_depth;
  const bool u85 = layout.product == Product::U85;
  const uint32_t ub = layout.ofm_ublock_depth;
  bool ok = shape.ofm_depth != 0 && inputs != 0 && shape.kernel_height != 0 && shape.kernel_width != 0 && (shape.dilation_x == 1 || shape.dilation_x == 2) &&
            (shape.dilation_y == 1 || shape.dilation_y == 2) && shape.stride_x - 1 < 3 && shape.stride_y - 1 < 3 && layout.ofm_block_depth != 0;
  ok = ok && (u85 ? (ub == 8 || ub == 16) && layout.ifm_block_depth != 0 && layout.ifm_block_depth % 8 == 0 : (ub == 4 || ub == 8));
  ok = ok && layout.ofm_block_depth % ub == 0;
  if (!ok) [[unlikely]] return false;
  const uint64_t needed = uint64_t{shape.ofm_depth} * shape.kernel_height * shape.kernel_width * inputs;
  if (needed > kMostOrderedValues || source.size() < needed) [[unlikely]] return false;
  for (uint64_t k = 0; k < needed; ++k) {
    if (source[k] < -255 || source[k] > 255) [[unlikely]] return false;
  }
  const uint64_t start = out.count();
  OrderSource src{shape, source, inputs};
  const bool done = u85 ? order_u85(layout, src, out) : order_u65(layout, src, out);
  if (!done || out.count() - start > kMostOrderedValues) [[unlikely]] {
    (void)out.resize(start);
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- MLW

namespace {

// Bits least significant first into bytes (3.1).
class BitWriter {
 public:
  explicit BitWriter(ByteBuffer& out) : out_(out) {}
  void put(uint32_t value, uint32_t bits) {
    for (uint32_t b = 0; b < bits; ++b) {
      accumulator_ |= ((value >> b) & 1u) << count_;
      if (++count_ == 8) flush();
    }
  }
  // Pads the partial byte with 1 bits (3.5).
  void align_with_ones() {
    if (count_ == 0) return;
    accumulator_ |= static_cast<uint8_t>(0xFF << count_);
    flush();
  }
  bool ok() const { return ok_; }

 private:
  void flush() {
    ok_ &= out_.put8(accumulator_);
    accumulator_ = 0;
    count_ = 0;
  }
  ByteBuffer& out_;
  uint8_t accumulator_ = 0;
  uint32_t count_ = 0;
  bool ok_ = true;
};

constexpr uint32_t fold(int32_t w) { return (static_cast<uint32_t>(w < 0 ? -w : w) << 1) | (w < 0 ? 1u : 0u); }
uint32_t bits_for(uint32_t v) { return v == 0 ? 1 : 32 - static_cast<uint32_t>(__builtin_clz(v)); }

struct SliceCoding {
  bool use_z = false;
  uint32_t zdiv = 0;
  bool uncompressed = false;
  uint32_t wdiv = 0;           // uncompressed: the index width u
  bool wtrunc = false;
  uint32_t palsize = 0;
  uint32_t palbits = 2;
  uint16_t palette[32] = {};
  int16_t index_of[512] = {};  // -1: not in the palette
  uint32_t index(uint32_t folded) const { return index_of[folded] >= 0 ? static_cast<uint32_t>(index_of[folded]) : folded + palsize; }
};

// The slice's symbols: the weight symbols (folded values) and, with zero runs, the run lengths (count + 1 of them: a new palette leads with a run).
struct SliceSymbols {
  explicit SliceSymbols(allocators::IAllocator& allocator) : weights(allocator), runs(allocator) {}
  List<uint16_t> weights;
  List<uint32_t> runs;
};

bool split_symbols(ArrayView<const int16_t> values, bool use_z, SliceSymbols& out) {
  out.weights.clear();
  out.runs.clear();
  if (!use_z) {
    for (int16_t v : values) {
      if (!out.weights.push_back(static_cast<uint16_t>(fold(v)))) [[unlikely]] return false;
    }
    return true;
  }
  uint32_t run = 0;
  for (int16_t v : values) {
    if (v == 0) {
      ++run;
      continue;
    }
    if (!out.runs.push_back(run) || !out.weights.push_back(static_cast<uint16_t>(fold(v)))) [[unlikely]] return false;
    run = 0;
  }
  if (out.weights.count() == 0) {
    // All zero: one weight of value 0 coded directly, then the rest as the closing run.
    if (!out.runs.push_back(0) || !out.weights.push_back(0) || !out.runs.push_back(run - 1)) [[unlikely]] return false;
    return true;
  }
  return out.runs.push_back(run);
}

uint64_t weight_symbol_cost(uint32_t index, uint32_t wdiv, bool trunc) {
  const uint32_t q = index >> wdiv;
  if (trunc) return 1 + (q > 0) + wdiv;
  return (q / 2 + 1) + (q / 2 + (q & 1)) + wdiv;
}

// Picks the cheapest coding of the slice by an estimate of its bits (header, palette, unary and remainder bits). Fills `best` and `best_symbols`.
bool choose_coding(ArrayView<const int16_t> values, SliceSymbols& scratch, SliceSymbols& best_symbols, SliceCoding& best) {
  uint64_t best_cost = UINT64_MAX;
  for (int32_t zoption = -1; zoption < 4; ++zoption) {
    const bool use_z = zoption >= 0;
    // The symbols depend only on whether zero runs are used: compute them once for the two cases.
    if (zoption <= 0 && !split_symbols(values, use_z, scratch)) [[unlikely]] return false;
    uint32_t histogram[512] = {};
    for (uint16_t f : scratch.weights) ++histogram[f];
    uint64_t z_cost = 0;
    if (use_z) {
      for (uint32_t run : scratch.runs) z_cost += (run >> zoption) + 1 + static_cast<uint32_t>(zoption);
    }
    // The palette candidates: the most frequent values first.
    uint16_t order[32];
    uint32_t distinct = 0;
    {
      bool taken[512] = {};
      for (uint32_t k = 0; k < 32; ++k) {
        uint32_t pick = 512, count = 0;
        for (uint32_t v = 0; v < 512; ++v) {
          if (!taken[v] && histogram[v] > count) {
            count = histogram[v];
            pick = v;
          }
        }
        if (pick == 512) break;
        taken[pick] = true;
        order[distinct++] = static_cast<uint16_t>(pick);
      }
    }
    static constexpr uint32_t kPaletteSizes[6] = {0, 2, 4, 8, 16, 32};
    for (uint32_t palsize : kPaletteSizes) {
      if (palsize > distinct) break;
      SliceCoding c;
      c.use_z = use_z;
      c.zdiv = use_z ? static_cast<uint32_t>(zoption) : 0;
      c.palsize = palsize;
      for (int16_t& i : c.index_of) i = -1;
      uint32_t largest_entry = 0;
      for (uint32_t k = 0; k < palsize; ++k) {
        c.palette[k] = order[k];
        c.index_of[order[k]] = static_cast<int16_t>(k);
        largest_entry = order[k] > largest_entry ? order[k] : largest_entry;
      }
      c.palbits = bits_for(largest_entry) < 2 ? 2 : bits_for(largest_entry);
      const uint64_t header = 36 + uint64_t{palsize} * c.palbits;
      uint32_t largest_index = 0;
      for (uint32_t v = 0; v < 512; ++v) {
        if (histogram[v]) largest_index = c.index(v) > largest_index ? c.index(v) : largest_index;
      }
      for (uint32_t wdiv = 0; wdiv <= 5; ++wdiv) {
        const bool trunc = (largest_index >> wdiv) <= 2;
        uint64_t cost = header + z_cost + 12;
        for (uint32_t v = 0; v < 512; ++v) {
          if (histogram[v]) cost += uint64_t{histogram[v]} * weight_symbol_cost(c.index(v), wdiv, trunc);
        }
        if (cost < best_cost) {
          best_cost = cost;
          best = c;
          best.wdiv = wdiv;
          best.wtrunc = trunc;
          best.uncompressed = false;
          if (!best_symbols.weights.resize(0) || !best_symbols.weights.append(scratch.weights.view()) || !best_symbols.runs.resize(0) ||
              !best_symbols.runs.append(scratch.runs.view())) [[unlikely]] {
            return false;
          }
        }
      }
      if (palsize == 0) {
        // Uncompressed indices of u = PALBITS + 2 bits (3.3): the width of the largest folded value, at least 2.
        const uint32_t u = bits_for(largest_index) < 2 ? 2 : bits_for(largest_index);
        const uint64_t cost = header + z_cost + uint64_t{scratch.weights.count()} * u;
        if (u <= 9 && cost < best_cost) {
          best_cost = cost;
          best = c;
          best.uncompressed = true;
          best.wdiv = u;
          best.palbits = u;
          best.wtrunc = false;
          if (!best_symbols.weights.resize(0) || !best_symbols.weights.append(scratch.weights.view()) || !best_symbols.runs.resize(0) ||
              !best_symbols.runs.append(scratch.runs.view())) [[unlikely]] {
            return false;
          }
        }
      }
    }
  }
  return best_cost != UINT64_MAX;
}

// The weight quotient codes (3.4) of the symbols, one position at a time.
class WeightCodes {
 public:
  WeightCodes(const SliceSymbols& symbols, const SliceCoding& coding) : symbols_(symbols), coding_(coding) {}
  // The next code, and whether it completes a symbol (then `symbol` is its index in the slice).
  uint32_t next(bool* completes, uint32_t* symbol) {
    if (pending_ < 0) pending_ = coding_.uncompressed ? 0 : static_cast<int64_t>(coding_.index(symbols_.weights[next_]) >> coding_.wdiv);
    uint32_t code;
    if (coding_.wtrunc || coding_.uncompressed || pending_ < 2) {
      code = static_cast<uint32_t>(pending_);
      *completes = true;
    } else {
      code = 2;
      pending_ -= 2;
      *completes = false;
    }
    if (*completes) {
      *symbol = next_++;
      pending_ = -1;
    }
    return code;
  }

 private:
  const SliceSymbols& symbols_;
  const SliceCoding& coding_;
  uint32_t next_ = 0;
  int64_t pending_ = -1;
};

// The zero-run unary bits (q ones then a zero per run), then ones forever.
class RunBits {
 public:
  RunBits(const SliceSymbols& symbols, uint32_t zdiv) : symbols_(symbols), zdiv_(zdiv) {}
  // The next bit; `completes` when it is the zero that ends run `*symbol`.
  uint32_t next(bool* completes, uint32_t* symbol) {
    *completes = false;
    if (next_ >= symbols_.runs.count()) return 1;
    if (pending_ < 0) pending_ = symbols_.runs[next_] >> zdiv_;
    if (pending_ > 0) {
      --pending_;
      return 1;
    }
    *completes = true;
    *symbol = static_cast<uint32_t>(next_++);
    pending_ = -1;
    return 0;
  }

 private:
  const SliceSymbols& symbols_;
  uint32_t zdiv_;
  uint64_t next_ = 0;
  int64_t pending_ = -1;
};

void encode_slice(BitWriter& bits, const SliceCoding& c, const SliceSymbols& s) {
  const uint32_t w_cnt = static_cast<uint32_t>(s.weights.count());
  const uint32_t z_cnt = c.use_z ? w_cnt + 1 : 0;   // NEWPAL = 1
  bits.put(c.use_z ? c.zdiv : 6, 3);
  bits.put(w_cnt - 1, 15);
  bits.put(c.uncompressed ? 7 : c.wdiv, 3);
  bits.put(c.wtrunc ? 1 : 0, 1);
  bits.put(1, 1);                                    // NEWPAL
  bits.put(0, 5);                                    // DIROFS
  bits.put(c.palsize ? c.palsize - 1 : 0, 5);
  bits.put(c.palbits - 2, 3);
  for (uint32_t k = 0; k < c.palsize; ++k) bits.put(c.palette[k], c.palbits);

  WeightCodes codes(s, c);
  RunBits runs(s, c.zdiv);
  const uint32_t z_unary_len = c.zdiv < 3 ? 12 : 8;
  const uint32_t wmask = (1u << c.wdiv) - 1, zmask = (1u << c.zdiv) - 1;
  uint32_t w_pos = 0, z_pos = 0;
  // The symbols completed in the previous chunk (their remainders follow the next chunk's unary parts).
  uint32_t prev_w[12], prev_z[12];
  uint32_t prev_w_count = 0, prev_z_count = 0;
  for (;;) {
    const int64_t balance = c.use_z ? int64_t{w_pos} - z_pos : 0;
    const bool w_en = (balance < 8 || !c.use_z) && w_pos < w_cnt;
    const bool z_en = c.use_z && balance >= 0 && z_pos < z_cnt;
    uint32_t cur_w[12], cur_z[12];
    uint32_t cur_w_count = 0, cur_z_count = 0;
    uint32_t wunary0 = 0, wunary1 = 0, wunary1_bits = 0;
    if (w_en) {
      const uint32_t max = c.uncompressed ? (c.wdiv > 5 ? 8 : 12) : 12;
      for (uint32_t i = 0; i < max && cur_w_count < w_cnt - w_pos; ++i) {
        bool completes = false;
        uint32_t symbol = 0;
        const uint32_t code = codes.next(&completes, &symbol);
        if (code > 0) {
          wunary0 |= 1u << i;
          wunary1 |= (code == 2 ? 1u : 0u) << wunary1_bits;
          ++wunary1_bits;
        }
        if (completes) cur_w[cur_w_count++] = symbol;
      }
      if (!c.uncompressed) bits.put(wunary0, 12);
    }
    if (z_en) {
      for (uint32_t i = 0; i < z_unary_len; ++i) {
        bool completes = false;
        uint32_t symbol = 0;
        bits.put(runs.next(&completes, &symbol), 1);
        if (completes) cur_z[cur_z_count++] = symbol;
      }
    }
    if (w_en) bits.put(wunary1, wunary1_bits);
    for (uint32_t k = 0; k < prev_w_count; ++k) bits.put(c.index(s.weights[prev_w[k]]) & wmask, c.wdiv);
    for (uint32_t k = 0; k < prev_z_count; ++k) bits.put(s.runs[prev_z[k]] & zmask, c.zdiv);
    if (!w_en && !z_en) break;
    w_pos += cur_w_count;
    z_pos += cur_z_count;
    for (uint32_t k = 0; k < cur_w_count; ++k) prev_w[k] = cur_w[k];
    for (uint32_t k = 0; k < cur_z_count; ++k) prev_z[k] = cur_z[k];
    prev_w_count = cur_w_count;
    prev_z_count = cur_z_count;
  }
}

}  // namespace

bool mlw_encode(ArrayView<const int16_t> values, ByteBuffer& out) {
  for (int16_t v : values) {
    if (v < -255 || v > 255) [[unlikely]] return false;
  }
  const uint64_t start = out.size();
  allocators::IAllocator& allocator = out.allocator();
  SliceSymbols scratch(allocator), symbols(allocator);
  BitWriter bits(out);
  for (uint64_t at = 0; at < values.size(); at += kMlwMaxSliceWeights) {
    const uint64_t n = values.size() - at < kMlwMaxSliceWeights ? values.size() - at : kMlwMaxSliceWeights;
    const ArrayView<const int16_t> slice = values.subview(at, n);
    SliceCoding coding;
    if (!choose_coding(slice, scratch, symbols, coding)) [[unlikely]] {
      out.truncate(start);
      return false;
    }
    encode_slice(bits, coding, symbols);
  }
  bits.put(7, 3);   // ZDIV = 7: end of stream
  bits.align_with_ones();
  while (bits.ok() && (out.size() - start) % kWeightStreamAlignment != 0) {
    if (!out.put8(0xFF)) [[unlikely]] break;
  }
  if (!bits.ok() || (out.size() - start) % kWeightStreamAlignment != 0) [[unlikely]] {
    out.truncate(start);
    return false;
  }
  return true;
}

}  // namespace hardware::ethos_u
