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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vp8Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vp8Tables.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

namespace hardware::intel_gen8 {

namespace {
namespace t = vp8_tables;

constexpr uint32_t kSize24 = 1u << 24;

bool valid_output(PixelFormat format) {
  return format == PixelFormat::Bgra8888 || format == PixelFormat::I420 || format == PixelFormat::Nv12 || format == PixelFormat::P010;
}

int clamp(int v, int low, int high) { return v < low ? low : v > high ? high : v; }

// The boolean decoder of RFC 6386 7.3: a two-byte value whose high byte is compared with the split; bytes past the end read as 0.
class BoolReader {
 public:
  BoolReader(ConstByteView data, uint32_t base) : data_(data), base_(base) {
    value_ = (uint32_t{byte(0)} << 8) | byte(1);
    pos_ = 2;
  }
  bool bit(uint32_t probability) {
    const uint32_t split = 1 + (((range_ - 1) * probability) >> 8);
    const uint32_t big_split = split << 8;
    const bool one = value_ >= big_split;
    range_ = one ? range_ - split : split;
    value_ = one ? value_ - big_split : value_;
    while (range_ < 128) {
      value_ <<= 1;
      range_ <<= 1;
      if (++bit_count_ == 8) {
        bit_count_ = 0;
        value_ |= byte(pos_++);
      }
    }
    return one;
  }
  bool flag() { return bit(128); }
  uint32_t literal(uint32_t bits) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < bits; ++i) v = (v << 1) | uint32_t{flag()};
    return v;
  }
  // A magnitude of `bits` and a sign after it (RFC 6386 9.3, 9.6, 9.11).
  int signed_value(uint32_t bits) {
    const int v = static_cast<int>(literal(bits));
    return flag() ? -v : v;
  }
  // The optional form: a flag, then the signed value; 0 when the flag is clear.
  int optional_signed(uint32_t bits) { return flag() ? signed_value(bits) : 0; }
  // The bit of the whole frame that enters the window next: the window holds the bits before it.
  uint64_t next_bit() const { return uint64_t{base_} * 8 + uint64_t{pos_ - 1} * 8 + bit_count_; }
  uint8_t window() const { return static_cast<uint8_t>(value_ >> 8); }
  uint8_t range() const { return static_cast<uint8_t>(range_); }

 private:
  uint8_t byte(uint64_t i) const { return i < data_.size() ? data_[i] : 0; }

  ConstByteView data_;
  uint32_t base_;
  uint32_t value_ = 0, range_ = 255, bit_count_ = 0;
  uint64_t pos_ = 0;
};

void default_probabilities(Gen8Vp8Probabilities* p) {
  for (uint32_t i = 0; i < kGen8Vp8CoefProbBytes; ++i) p->coef[i] = t::kCoefDefault[i];
  for (uint32_t i = 0; i < 4; ++i) p->y_mode[i] = t::kYModeDefault[i];
  for (uint32_t i = 0; i < 3; ++i) p->uv_mode[i] = t::kUvModeDefault[i];
  for (uint32_t c = 0; c < 2; ++c)
    for (uint32_t i = 0; i < 19; ++i) p->mv[c][i] = t::kMvDefault[c * 19 + i];
}

uint16_t dc_quant(int q, int delta) { return t::kDcQuant[clamp(q + delta, 0, 127)]; }
uint16_t ac_quant(int q, int delta) { return t::kAcQuant[clamp(q + delta, 0, 127)]; }
}  // namespace

// ---------------------------------------------------------------- the frame header (RFC 6386 9, 19.1, 19.2)

bool gen8_vp8_parse(ConstByteView frame, const Gen8Vp8Stream& stream, Gen8Vp8Header* out) {
  if (out == nullptr || frame.size() < 3 || frame.size() > UINT32_MAX) [[unlikely]] return false;
  Gen8Vp8Header& h = *out;
  h = Gen8Vp8Header{};
  const uint32_t tag = frame[0] | (uint32_t{frame[1]} << 8) | (uint32_t{frame[2]} << 16);
  h.key_frame = (tag & 1) == 0;
  h.version = static_cast<uint8_t>((tag >> 1) & 7);
  h.show_frame = ((tag >> 4) & 1) != 0;
  h.first_partition_size = tag >> 5;
  h.persistent = stream.persistent;
  Gen8Vp8Persistent& p = h.persistent;
  uint32_t pos = 3;
  if (h.key_frame) {
    if (frame.size() < 10 || frame[3] != 0x9d || frame[4] != 0x01 || frame[5] != 0x2a) [[unlikely]] return false;
    const uint32_t w = frame[6] | (uint32_t{frame[7]} << 8), hh = frame[8] | (uint32_t{frame[9]} << 8);
    p.width = w & 0x3fff;
    p.height = hh & 0x3fff;
    p.horizontal_scale = static_cast<uint8_t>(w >> 14);
    p.vertical_scale = static_cast<uint8_t>(hh >> 14);
    if (p.width == 0 || p.height == 0) [[unlikely]] return false;
    pos = 10;
    // The key frame resets (9.11, 9.3, 9.7): the probabilities, the segment values, the loop-filter deltas, the sign biases.
    default_probabilities(&h.probs);
    for (uint32_t s = 0; s < 4; ++s) p.segment_quant[s] = p.segment_filter[s] = p.ref_lf_delta[s] = p.mode_lf_delta[s] = 0;
    p.segment_absolute = false;
  } else {
    if (!stream.persistent.have_key) [[unlikely]] return false;
    h.probs = stream.probs;
  }
  h.header_bytes = pos;
  if (h.first_partition_size == 0 || frame.size() - pos < h.first_partition_size) [[unlikely]] return false;
  h.partition0_end = pos + h.first_partition_size;

  BoolReader bc(frame.subview(pos, h.first_partition_size), pos);
  if (h.key_frame) {
    h.color_space = bc.flag();
    h.clamping_type = bc.flag();
  }
  h.segmentation = bc.flag();
  if (h.segmentation) {
    h.update_map = bc.flag();
    h.update_data = bc.flag();
    if (h.update_data) {
      p.segment_absolute = bc.flag();
      for (int8_t& q : p.segment_quant) q = static_cast<int8_t>(bc.optional_signed(7));
      for (int8_t& f : p.segment_filter) f = static_cast<int8_t>(bc.optional_signed(6));
    }
    if (h.update_map)
      for (uint8_t& prob : p.segment_tree_probs) prob = bc.flag() ? static_cast<uint8_t>(bc.literal(8)) : 255;
  }
  h.simple_filter = bc.flag();
  h.filter_level = static_cast<uint8_t>(bc.literal(6));
  h.sharpness = static_cast<uint8_t>(bc.literal(3));
  h.lf_delta_enabled = bc.flag();
  if (h.lf_delta_enabled) {
    h.lf_delta_update = bc.flag();
    if (h.lf_delta_update) {
      for (int8_t& d : p.ref_lf_delta)
        if (bc.flag()) d = static_cast<int8_t>(bc.signed_value(6));
      for (int8_t& d : p.mode_lf_delta)
        if (bc.flag()) d = static_cast<int8_t>(bc.signed_value(6));
    }
  }
  h.log2_partitions = static_cast<uint8_t>(bc.literal(2));

  // The token partitions (9.5): their sizes, three bytes each but for the last, follow the first partition.
  const uint32_t count = 1u << h.log2_partitions;
  const uint32_t table = 3 * (count - 1);
  if (frame.size() - h.partition0_end < table) [[unlikely]] return false;
  uint64_t start = uint64_t{h.partition0_end} + table;
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t left = frame.size() - start;
    uint64_t size = left;
    if (i + 1 < count) {
      const uint64_t at = uint64_t{h.partition0_end} + 3 * i;
      size = frame[at] | (uint64_t{frame[at + 1]} << 8) | (uint64_t{frame[at + 2]} << 16);
    }
    if (size > left) [[unlikely]] return false;
    h.partition_offset[i] = static_cast<uint32_t>(start);
    h.partition_size[i] = static_cast<uint32_t>(size);
    start += size;
  }

  h.q_index = static_cast<uint8_t>(bc.literal(7));
  for (int8_t& d : h.q_delta) d = static_cast<int8_t>(bc.optional_signed(4));

  if (h.key_frame) {
    h.refresh_golden = h.refresh_alt = true;
  } else {
    h.refresh_golden = bc.flag();
    h.refresh_alt = bc.flag();
    h.copy_to_golden = h.refresh_golden ? 0 : static_cast<uint8_t>(bc.literal(2));
    h.copy_to_alt = h.refresh_alt ? 0 : static_cast<uint8_t>(bc.literal(2));
    h.sign_bias_golden = bc.flag();
    h.sign_bias_alt = bc.flag();
    if (h.copy_to_golden == 3 || h.copy_to_alt == 3) [[unlikely]] return false;
  }
  h.refresh_entropy = bc.flag();
  h.refresh_last = h.key_frame || bc.flag();
  for (uint32_t i = 0; i < kGen8Vp8CoefProbBytes; ++i)
    if (bc.bit(t::kCoefUpdate[i])) h.probs.coef[i] = static_cast<uint8_t>(bc.literal(8));
  h.mb_no_coeff_skip = bc.flag();
  if (h.mb_no_coeff_skip) h.prob_skip_false = static_cast<uint8_t>(bc.literal(8));
  if (!h.key_frame) {
    h.prob_intra = static_cast<uint8_t>(bc.literal(8));
    h.prob_last = static_cast<uint8_t>(bc.literal(8));
    h.prob_golden = static_cast<uint8_t>(bc.literal(8));
    if (bc.flag())
      for (uint8_t& prob : h.probs.y_mode) prob = static_cast<uint8_t>(bc.literal(8));
    if (bc.flag())
      for (uint8_t& prob : h.probs.uv_mode) prob = static_cast<uint8_t>(bc.literal(8));
    for (uint32_t c = 0; c < 2; ++c)
      for (uint32_t i = 0; i < 19; ++i)
        if (bc.bit(t::kMvUpdate[c * 19 + i])) {
          const uint32_t x = bc.literal(7);
          h.probs.mv[c][i] = static_cast<uint8_t>(x != 0 ? x << 1 : 1);
        }
  }
  // Where the macroblock headers start: within the first partition (a header that ran past it read zeros, which a valid frame never
  // needs).
  const uint64_t next = bc.next_bit();
  if ((next >> 3) > h.partition0_end) [[unlikely]] return false;
  h.next_bit = static_cast<uint32_t>(next);
  h.window = bc.window();
  h.range = bc.range();
  p.have_key = true;
  return true;
}

void gen8_vp8_commit(const Gen8Vp8Header& h, Gen8Vp8Stream* stream) {
  stream->persistent = h.persistent;
  if (h.refresh_entropy) {
    stream->probs = h.probs;
  } else if (h.key_frame) {
    default_probabilities(&stream->probs);   // what the key frame reset them to before its own updates
  }
}

void gen8_vp8_forget(Gen8Vp8Stream* stream) {
  stream->persistent = Gen8Vp8Persistent{};   // a new stream: nothing of the old one carries over (have_key false)
  default_probabilities(&stream->probs);
}

// ---------------------------------------------------------------- the engine's view of the header

bool gen8_vp8_picture_from_header(const Gen8Vp8Header& h, Gen8Vp8Picture* out) {
  const Gen8Vp8Persistent& s = h.persistent;
  const uint32_t mbw = (s.width + 15) / 16, mbh = (s.height + 15) / 16;
  if (out == nullptr || mbw == 0 || mbh == 0 || mbw > kGen8MfxMaxMbs || mbh > kGen8MfxMaxMbs || h.log2_partitions > 3) [[unlikely]]
    return false;
  Gen8Vp8Picture p;
  p.width_mbs = mbw;
  p.height_mbs = mbh;
  p.log2_partitions = h.log2_partitions;
  p.sharpness = h.sharpness & 7;
  p.altref_sign_bias = !h.key_frame && h.sign_bias_alt;
  p.golden_sign_bias = !h.key_frame && h.sign_bias_golden;
  p.mode_ref_lf_delta = h.lf_delta_enabled;
  p.mb_no_coeff_skip = h.mb_no_coeff_skip;
  p.segmentation = h.segmentation;
  p.update_mb_segment_map = h.segmentation && h.update_map;
  p.segment_stream_in = h.segmentation && !h.update_map;
  p.segment_stream_out = h.segmentation && h.update_map;
  p.key_frame = h.key_frame;
  p.simple_filter = h.simple_filter;
  p.chroma_full_pixel = h.version == 3;
  p.bilinear_mc = h.version != 0 && h.version <= 3;
  // Each segment's filter level and dequantisation factors (9.3, 9.6, 14.1: as Vp8Decoder computes them).
  for (uint32_t seg = 0; seg < 4; ++seg) {
    int level = h.filter_level, q = h.q_index;
    if (h.segmentation) {
      level = s.segment_absolute ? s.segment_filter[seg] : level + s.segment_filter[seg];
      q = s.segment_absolute ? s.segment_quant[seg] : q + s.segment_quant[seg];
    }
    p.filter_level[seg] = static_cast<uint8_t>(clamp(level, 0, 63));
    q = clamp(q, 0, 127);
    uint16_t* v = p.quant[seg];
    v[0] = dc_quant(q, h.q_delta[0]);                                        // Y1 DC
    v[1] = ac_quant(q, 0);                                                    // Y1 AC
    const uint16_t uv_dc = dc_quant(q, h.q_delta[3]);
    v[2] = uv_dc > 132 ? uint16_t{132} : uv_dc;                               // UV DC
    v[3] = ac_quant(q, h.q_delta[4]);                                         // UV AC
    v[4] = static_cast<uint16_t>(dc_quant(q, h.q_delta[1]) * 2);              // Y2 DC
    const uint32_t y2_ac = (uint32_t{ac_quant(q, h.q_delta[2])} * 101581) >> 16;   // x 155 / 100
    v[5] = static_cast<uint16_t>(y2_ac < 8 ? 8 : y2_ac);                     // Y2 AC
  }
  for (uint32_t i = 0; i < 3; ++i) p.segment_tree_probs[i] = s.segment_tree_probs[i];
  p.prob_skip_false = h.mb_no_coeff_skip ? h.prob_skip_false : 0;
  p.prob_intra = h.prob_intra;
  p.prob_last = h.prob_last;
  p.prob_golden = h.prob_golden;
  for (uint32_t i = 0; i < 4; ++i) p.y_mode_probs[i] = h.probs.y_mode[i];
  for (uint32_t i = 0; i < 3; ++i) p.uv_mode_probs[i] = h.probs.uv_mode[i];
  for (uint32_t c = 0; c < 2; ++c)
    for (uint32_t i = 0; i < 19; ++i) p.mv_probs[c][i] = h.probs.mv[c][i];
  for (uint32_t i = 0; i < 4; ++i) {
    p.ref_lf_delta[i] = s.ref_lf_delta[i];
    p.mode_lf_delta[i] = s.mode_lf_delta[i];
  }
  *out = p;
  return true;
}

// Partition 0 from the byte holding the next bit, with the bits of that byte the decoder has already taken (vaapi's reading of the
// fields, status file); every size one more than the bytes (the same). The token partitions as they lie in the frame.
bool gen8_vp8_partitions_from_header(const Gen8Vp8Header& h, Gen8Vp8Partitions* out) {
  if (out == nullptr || h.log2_partitions > 3 || (h.next_bit >> 3) > h.partition0_end || h.range < 128) [[unlikely]] return false;
  Gen8Vp8Partitions t;
  const uint32_t first = h.next_bit >> 3;
  t.bool_count = static_cast<uint8_t>(h.next_bit & 7);
  t.first_mb_bit = static_cast<uint8_t>(h.next_bit & 7);
  t.bool_value = h.window;
  t.bool_range = h.range;
  t.offset[0] = first;
  t.size[0] = h.partition0_end - first + 1;
  const uint32_t count = 1u << h.log2_partitions;
  for (uint32_t i = 0; i < count; ++i) {
    if (h.partition_size[i] >= kSize24 - 1) [[unlikely]] return false;
    t.offset[i + 1] = h.partition_offset[i];
    t.size[i + 1] = h.partition_size[i] + 1;
  }
  if (t.size[0] >= kSize24) [[unlikely]] return false;
  *out = t;
  return true;
}

// ---------------------------------------------------------------- the session

IntelGen8Vp8Decoder::IntelGen8Vp8Decoder(allocators::IAllocator& allocator, const SharedPointer<Gen8VideoShared>& shared, const DecoderConfig& config)
    : allocator_(allocator), shared_(shared), config_(config), core_(allocator, shared), i420_(allocator), out_(allocator) {
  default_probabilities(&stream_.probs);
}

IntelGen8Vp8Decoder::~IntelGen8Vp8Decoder() {
  core_.detach();   // the surfaces (release_engine) and the context go before the members do
}

bool IntelGen8Vp8Decoder::prepare() {
  if (config_.codec != VideoCodec::Vp8 || !config_.codec_config.empty() || !valid_output(config_.output)) [[unlikely]] return false;
  return core_.attach(*this);
}

void IntelGen8Vp8Decoder::reset() {
  gen8_vp8_forget(&stream_);
  {
    Gen8VideoEngineLease lease(*shared_, core_);   // the surfaces' flags change under the engine lock (release_engine)
    for (bool& held : holds_picture_) held = false;
  }
  last_ = golden_ = alt_ = -1;
  pending_ = false;
}

void IntelGen8Vp8Decoder::release_surfaces() {
  for (Gen8GgttBuffer& s : surfaces_) s.release();
  for (bool& held : holds_picture_) held = false;
  coef_probs_.release();
  segmentation_.release();
  intra_row_.release();
  deblocking_row_.release();
  bsd_mpc_row_.release();
  mpr_row_.release();
  mb_width_ = mb_height_ = 0;
}

MemStatus IntelGen8Vp8Decoder::open_surfaces(IntelGen8Gt& gt, uint32_t mb_width, uint32_t mb_height) {
  if (mb_width == mb_width_ && mb_height == mb_height_) return MemStatus::Ok;
  release_surfaces();
  if (!intel_mfx::nv12_tiled_layout(mb_width * 16, mb_height * 16, &layout_)) [[unlikely]] return MemStatus::BadArgument;
  MemStatus s = gen8_mfx_scratch(Gen8MfxStandard::Vp8, mb_width, mb_height, false, &scratch_);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, intra_row_, scratch_.intra_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, deblocking_row_, scratch_.deblocking_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, bsd_mpc_row_, scratch_.bsd_mpc_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, mpr_row_, scratch_.mpr_row);
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, segmentation_, scratch_.segmentation);   // zeroed: every segment 0
  if (s == MemStatus::Ok) s = core_.ensure_buffer(gt, coef_probs_, kGen8Vp8CoefProbBytes);
  if (s != MemStatus::Ok) [[unlikely]] {
    release_surfaces();
    return s;
  }
  mb_width_ = mb_width;
  mb_height_ = mb_height;
  return MemStatus::Ok;
}

int IntelGen8Vp8Decoder::free_slot() const {
  int slot = 0;
  while (slot == last_ || slot == golden_ || slot == alt_) ++slot;   // at most three are referenced: one of four is free
  return slot;
}

// The reference moves of 9.7 and 9.8 in Vp8Decoder's order: the copy to the alternate reference, then to the golden one (which sees
// the alternate reference already moved), then the refreshes with the new frame.
void IntelGen8Vp8Decoder::update_references(int slot) {
  const Gen8Vp8Header& h = header_;
  const int8_t s = static_cast<int8_t>(slot);
  if (h.key_frame) {
    last_ = golden_ = alt_ = s;
    return;
  }
  if (h.copy_to_alt == 1) alt_ = last_;
  else if (h.copy_to_alt == 2) alt_ = golden_;
  if (h.copy_to_golden == 1) golden_ = last_;
  else if (h.copy_to_golden == 2) golden_ = alt_;
  if (h.refresh_golden) golden_ = s;
  if (h.refresh_alt) alt_ = s;
  if (h.refresh_last) last_ = s;
}

MemStatus IntelGen8Vp8Decoder::decode_locked(IntelGen8Gt& gt, ConstByteView frame, int slot) {
  Gen8Vp8Decode d;
  if (!gen8_vp8_picture_from_header(header_, &d.picture) || !gen8_vp8_partitions_from_header(header_, &d.partitions)) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus s = open_surfaces(gt, d.picture.width_mbs, d.picture.height_mbs);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // The references, decoded here (a key frame has none).
  if (!header_.key_frame) {
    const int8_t refs[3] = {last_, golden_, alt_};
    for (uint32_t i = 0; i < 3; ++i) {
      const int r = refs[i];
      if (r < 0 || r >= kSurfaces || !holds_picture_[r] || !surfaces_[r].valid()) [[unlikely]] return MemStatus::NotReady;
      d.references[i] = surfaces_[r].ggtt();
    }
  }
  if ((s = core_.ensure_buffer(gt, surfaces_[slot], layout_.size)) != MemStatus::Ok) [[unlikely]] return s;

  // The coefficient probabilities in force, in the order of the token tables.
  ByteView probs = coef_probs_.view();
  if (probs.size() < kGen8Vp8CoefProbBytes ||
      !probs.first(kGen8Vp8CoefProbBytes).copy_from(ConstByteView(header_.probs.coef, kGen8Vp8CoefProbBytes))) [[unlikely]]
    return MemStatus::BadArgument;
  coef_probs_.clean();
  // A key frame that codes no map leaves every macroblock in segment 0.
  if (header_.key_frame && !(header_.segmentation && header_.update_map)) {
    segmentation_.view().fill(0);
    segmentation_.clean();
  }
  d.picture.coeff_probs = Gen8MfxAddress{coef_probs_.ggtt(), 0};
  if (header_.segmentation) d.picture.segmentation_map = Gen8MfxAddress{segmentation_.ggtt(), 0};

  uint64_t bytes = 0;
  const ConstByteView pieces[1] = {frame};
  if ((s = core_.upload_bitstream(gt, ArrayView<const ConstByteView>(pieces), &bytes)) != MemStatus::Ok) [[unlikely]] return s;

  d.output = Gen8MfxSurface{0, mb_width_ * 16, mb_height_ * 16, layout_.pitch, Gen8MfxSurfaceFormat::Planar420, true, layout_.chroma_offset_rows, 0};
  d.output_address = surfaces_[slot].ggtt();
  d.bitstream = Gen8MfxAddress{core_.bitstream_ggtt(), 0};
  d.bitstream_end = core_.bitstream_ggtt() + core_.bitstream_buffer_bytes();
  d.intra_row = intra_row_.ggtt();
  d.deblocking_row = deblocking_row_.ggtt();
  d.bsd_mpc_row = bsd_mpc_row_.ggtt();
  d.mpr_row = mpr_row_.ggtt();
  const uint64_t dwords = gen8_mfx_vp8_picture_dwords(d);
  if (dwords == 0) [[unlikely]] return MemStatus::BadArgument;

  intel_mem::IntelMemCommandWriter w;
  if ((s = core_.begin_batch(gt, dwords, &w)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = gen8_mfx_vp8_picture(w, d)) != MemStatus::Ok) [[unlikely]] return s;
  Gen8VideoStatusBlock status;
  if ((s = core_.run(gt, w, Gen8VideoStatusSet::Decode, &status)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t error_status = 0;
  if (status.value(Gen8VideoStatusRegister::MfdErrorStatus, &error_status) && error_status != 0) [[unlikely]] {
    ++error_reports_;
    last_error_status_ = error_status;
  }
  holds_picture_[slot] = true;
  if (!header_.show_frame) return MemStatus::Ok;
  // A shown frame is read back here, while the lease keeps the surface alive.
  surfaces_[slot].invalidate();
  const uint32_t width = header_.persistent.width, height = header_.persistent.height;
  if (!i420_.allocate({width, height, PixelFormat::I420})) [[unlikely]] return MemStatus::OutOfMemory;
  if (!intel_mfx::detile_nv12_to_i420(surfaces_[slot].view(), layout_, width, height, i420_)) [[unlikely]] return MemStatus::BadArgument;
  return MemStatus::Ok;
}

SubmitResult IntelGen8Vp8Decoder::submit(const VideoPacket& packet) {
  if (!core_.attached()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (pending_) return SubmitResult::Full;
  if (packet.data.empty()) {   // a dropped frame: the last picture again
    if (!have_picture_) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    ++stats_.packets;
    pending_ = true;
    pts_ = packet.pts_us;
    keyframe_ = false;
    return SubmitResult::Accepted;
  }
  Gen8Vp8Picture size_check;
  if (!gen8_vp8_parse(packet.data, stream_, &header_) || !gen8_vp8_picture_from_header(header_, &size_check)) [[unlikely]] {
    gen8_vp8_forget(&stream_);   // wait for the next key frame
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  gen8_vp8_commit(header_, &stream_);
  ++stats_.packets;
  stats_.bytes += packet.data.size();
  const int slot = free_slot();
  MemStatus s = MemStatus::NotReady;
  {
    Gen8VideoEngineLease lease(*shared_, core_);
    holds_picture_[slot] = false;   // set again once the engine has decoded the frame into it
    if (lease.usable()) s = decode_locked(lease.gt(), packet.data, slot);
  }
  update_references(slot);
  if (s != MemStatus::Ok) [[unlikely]] {
    ++failed_;
    return SubmitResult::Invalid;
  }
  ++decoded_;
  if (header_.show_frame) {
    if (!out_.allocate({header_.persistent.width, header_.persistent.height, config_.output}) || !convert_frame(i420_.frame(), out_)) [[unlikely]] {
      ++stats_.errors;
      return SubmitResult::Invalid;
    }
    pending_ = true;
    have_picture_ = true;
    pts_ = packet.pts_us;
    keyframe_ = header_.key_frame;
  }
  return SubmitResult::Accepted;
}

bool IntelGen8Vp8Decoder::receive(VideoFrame* frame) {
  if (!pending_) return false;
  pending_ = false;
  *frame = out_.frame(pts_, keyframe_);
  frame->limited_range = config_.output != PixelFormat::Bgra8888;   // VP8 samples are limited range (BT.601)
  ++stats_.frames;
  return true;
}

VideoCodecStatistics IntelGen8Vp8Decoder::statistics() const {
  VideoCodecStatistics s = stats_;
  s.errors += failed_ + error_reports_;
  return s;
}

}  // namespace hardware::intel_gen8
