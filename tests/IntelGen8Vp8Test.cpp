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

// The Gen8 VP8 decode session (IntelGen8Vp8Decoder; docs/Hardware/Intel/Gen8Broadwell.md 13.1, 13.3 "VP8", 13.5; RFC 6386).
//
//  - gen8_vp8_parse on frames this test writes with a boolean encoder of its own (RFC 6386 7.3): every header field of key and
//    inter frames, segment and loop-filter updates and what persists from frame to frame, probabilities refreshed or restored, one
//    to eight token partitions; after the header the frame carries known bits, which a boolean decoder written here, started from
//    the state the parser reports (window, range, next bit), must read back: that is the state MFD_VP8_BSD_OBJECT hands the engine.
//    Then every frame of the VP8 files of tests/data (key and inter frames, hidden alternate references, segmentation, token
//    partitions, every version, a size change), with partitions checked against the frame's own size table; truncations at every
//    length and every bit flipped never crash and never give partitions outside the frame.
//  - the session on the GPU model with a media model in place of the engine: per frame the commands in 13.3's order (pipe mode
//    with the right output, NV12 surface, buffers, the indirect base before the picture state, BSP, picture state, BSD object), the
//    picture state against the header (sizes, flags, the dequantisation factors computed here, the coefficient probabilities in
//    their buffer, deltas, the segmentation map present exactly with segmentation), the partitions against the frame, and the three
//    references: each must hold the frame the test's own bookkeeping of RFC 6386 9.7 and 9.8 expects. The model writes a pattern
//    for each frame; every shown frame must come back as that pattern, cropped. Also: an empty packet, Full, reset, refusals
//    (configuration, a frame too large), a hang and memory running out at every allocation (the frames after a failed one fail
//    until the next key frame; nothing leaked), an error report, suspend, GT3's second engine.
//
// This does not show that the real engine decodes anything: the model checks the commands the document gives.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen8Gpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Video.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vp8Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vp8Tables.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Intel/IntelTiling.hpp"

using namespace hardware;
using namespace hardware::intel_gen8;
using namespace hardware::intel_mem;
using drivertest::FakeIntelGen8Gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> bytes;
  FILE* f = fopen(path, "rb");
  if (!f) return bytes;
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
  fclose(f);
  return bytes;
}

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// The frames of an IVF file: a 32-byte file header, then per frame its size (4 bytes), its time (8) and the frame.
std::vector<std::vector<uint8_t>> ivf_frames(const char* name) {
  const std::vector<uint8_t> f = read_file((std::string("tests/data/") + name).c_str());
  std::vector<std::vector<uint8_t>> frames;
  if (f.size() < 32 || memcmp(f.data(), "DKIF", 4) != 0) return frames;
  size_t at = 32;
  while (at + 12 <= f.size()) {
    const uint32_t size = f[at] | (f[at + 1] << 8) | (f[at + 2] << 16) | (uint32_t(f[at + 3]) << 24);
    at += 12;
    if (size > f.size() - at) break;
    frames.emplace_back(f.begin() + at, f.begin() + at + size);
    at += size;
  }
  return frames;
}

// ---------------------------------------------------------------- the test's boolean coder (RFC 6386 7.3)

class BoolWriter {
 public:
  void put(bool bit, uint32_t prob) {
    const uint32_t split = 1 + (((range_ - 1) * prob) >> 8);
    if (bit) {
      bottom_ += split;
      range_ -= split;
    } else {
      range_ = split;
    }
    while (range_ < 128) {
      range_ <<= 1;
      if (bottom_ & (1u << 31)) carry();
      bottom_ <<= 1;
      if (!--bit_count_) {
        out_.push_back(uint8_t(bottom_ >> 24));
        bottom_ &= (1u << 24) - 1;
        bit_count_ = 8;
      }
    }
  }
  void flag(bool b) { put(b, 128); }
  void literal(uint32_t v, uint32_t bits) {
    for (uint32_t i = bits; i-- > 0;) flag((v >> i) & 1);
  }
  void signed_value(int v, uint32_t bits) {
    literal(uint32_t(v < 0 ? -v : v), bits);
    flag(v < 0);
  }
  void optional_signed(int v, uint32_t bits) {
    flag(v != 0);
    if (v != 0) signed_value(v, bits);
  }
  std::vector<uint8_t> finish() {
    int c = bit_count_;
    uint32_t v = bottom_;
    if (v & (1u << (32 - c))) carry();
    v <<= c & 7;
    c >>= 3;
    while (--c >= 0) v <<= 8;
    for (int k = 0; k < 4; ++k) {
      out_.push_back(uint8_t(v >> 24));
      v <<= 8;
    }
    return out_;
  }

 private:
  void carry() {
    for (size_t i = out_.size(); i-- > 0;) {
      if (out_[i] != 255) {
        ++out_[i];
        return;
      }
      out_[i] = 0;
    }
  }
  std::vector<uint8_t> out_;
  uint32_t range_ = 255, bottom_ = 0;
  int bit_count_ = 24;
};

// A decoder that starts from the state the parser hands the engine: `window` compared with the split, then one bit of the frame at a
// time from `next_bit` on (the same arithmetic as the RFC's two-byte decoder, written bit by bit).
class ResumedReader {
 public:
  ResumedReader(const std::vector<uint8_t>& f, uint32_t next_bit, uint8_t window, uint8_t range)
      : f_(f), pos_(next_bit), value_(window), range_(range) {}
  bool bit(uint32_t prob) {
    const uint32_t split = 1 + (((range_ - 1) * prob) >> 8);
    const bool one = value_ >= split;
    if (one) {
      value_ -= split;
      range_ -= split;
    } else {
      range_ = split;
    }
    while (range_ < 128) {
      const uint64_t byte = pos_ >> 3;
      const uint32_t b = byte < f_.size() ? (f_[byte] >> (7 - (pos_ & 7))) & 1 : 0;
      ++pos_;
      value_ = (value_ << 1) | b;
      range_ <<= 1;
    }
    return one;
  }

 private:
  const std::vector<uint8_t>& f_;
  uint64_t pos_;
  uint32_t value_, range_;
};

// ---------------------------------------------------------------- synthetic frames

struct Synth {
  bool key = true, show = true;
  uint32_t version = 0, width = 40, height = 24, hscale = 0, vscale = 0;
  bool color_space = false, clamping = true;
  bool segmentation = false, update_map = false, update_data = false, segment_absolute = false;
  int segment_quant[4] = {}, segment_filter[4] = {};
  int tree_probs[3] = {-1, -1, -1};   // -1: not sent (255)
  bool simple_filter = false;
  uint32_t filter_level = 20, sharpness = 3;
  bool lf_adj = false, lf_update = false;
  int ref_delta[4] = {}, mode_delta[4] = {};
  bool ref_delta_sent[4] = {}, mode_delta_sent[4] = {};
  uint32_t log2_partitions = 0;
  uint32_t q_index = 40;
  int q_delta[5] = {};
  bool refresh_golden = false, refresh_alt = false, refresh_last = true, refresh_entropy = true;
  uint32_t copy_golden = 0, copy_alt = 0;
  bool sign_golden = false, sign_alt = false;
  std::vector<std::pair<uint32_t, uint8_t>> coef_updates;   // index, new probability
  bool skip = true;
  uint32_t prob_skip = 77, prob_intra = 60, prob_last = 140, prob_golden = 90;
  int y_mode[4] = {-1, -1, -1, -1}, uv_mode[3] = {-1, -1, -1};   // sent when [0] >= 0
  std::vector<std::pair<uint32_t, uint32_t>> mv_updates;    // index 0..37, 7-bit value
  std::vector<uint32_t> partition_sizes = {5};              // bytes of each token partition
};

// The tail written after the header: values and probabilities the resumed decoder must read back.
constexpr uint32_t kTailBits = 48;
uint32_t tail_prob(uint32_t i) { return 1 + (i * 37) % 254; }
bool tail_bit(uint32_t i) { return ((i * 7 + 3) % 5) < 2; }

std::vector<uint8_t> synth(const Synth& s) {
  BoolWriter w;
  if (s.key) {
    w.flag(s.color_space);
    w.flag(s.clamping);
  }
  w.flag(s.segmentation);
  if (s.segmentation) {
    w.flag(s.update_map);
    w.flag(s.update_data);
    if (s.update_data) {
      w.flag(s.segment_absolute);
      for (int q : s.segment_quant) w.optional_signed(q, 7);
      for (int f : s.segment_filter) w.optional_signed(f, 6);
    }
    if (s.update_map)
      for (int p : s.tree_probs) {
        w.flag(p >= 0);
        if (p >= 0) w.literal(uint32_t(p), 8);
      }
  }
  w.flag(s.simple_filter);
  w.literal(s.filter_level, 6);
  w.literal(s.sharpness, 3);
  w.flag(s.lf_adj);
  if (s.lf_adj) {
    w.flag(s.lf_update);
    if (s.lf_update) {
      for (int i = 0; i < 4; ++i) {
        w.flag(s.ref_delta_sent[i]);
        if (s.ref_delta_sent[i]) w.signed_value(s.ref_delta[i], 6);
      }
      for (int i = 0; i < 4; ++i) {
        w.flag(s.mode_delta_sent[i]);
        if (s.mode_delta_sent[i]) w.signed_value(s.mode_delta[i], 6);
      }
    }
  }
  w.literal(s.log2_partitions, 2);
  w.literal(s.q_index, 7);
  for (int d : s.q_delta) w.optional_signed(d, 4);
  if (!s.key) {
    w.flag(s.refresh_golden);
    w.flag(s.refresh_alt);
    if (!s.refresh_golden) w.literal(s.copy_golden, 2);
    if (!s.refresh_alt) w.literal(s.copy_alt, 2);
    w.flag(s.sign_golden);
    w.flag(s.sign_alt);
  }
  w.flag(s.refresh_entropy);
  if (!s.key) w.flag(s.refresh_last);
  for (uint32_t i = 0; i < kGen8Vp8CoefProbBytes; ++i) {
    int value = -1;
    for (const auto& u : s.coef_updates)
      if (u.first == i) value = u.second;
    w.put(value >= 0, vp8_tables::kCoefUpdate[i]);
    if (value >= 0) w.literal(uint32_t(value), 8);
  }
  w.flag(s.skip);
  if (s.skip) w.literal(s.prob_skip, 8);
  if (!s.key) {
    w.literal(s.prob_intra, 8);
    w.literal(s.prob_last, 8);
    w.literal(s.prob_golden, 8);
    w.flag(s.y_mode[0] >= 0);
    if (s.y_mode[0] >= 0)
      for (int p : s.y_mode) w.literal(uint32_t(p), 8);
    w.flag(s.uv_mode[0] >= 0);
    if (s.uv_mode[0] >= 0)
      for (int p : s.uv_mode) w.literal(uint32_t(p), 8);
    for (uint32_t i = 0; i < 38; ++i) {
      int value = -1;
      for (const auto& u : s.mv_updates)
        if (u.first == i) value = int(u.second);
      w.put(value >= 0, vp8_tables::kMvUpdate[i]);
      if (value >= 0) w.literal(uint32_t(value), 7);
    }
  }
  for (uint32_t i = 0; i < kTailBits; ++i) w.put(tail_bit(i), tail_prob(i));
  const std::vector<uint8_t> first = w.finish();
  std::vector<uint8_t> f;
  const uint32_t tag = (s.key ? 0u : 1u) | (s.version << 1) | (uint32_t(s.show) << 4) | (uint32_t(first.size()) << 5);
  f.push_back(uint8_t(tag));
  f.push_back(uint8_t(tag >> 8));
  f.push_back(uint8_t(tag >> 16));
  if (s.key) {
    f.insert(f.end(), {0x9d, 0x01, 0x2a});
    const uint32_t w16 = s.width | (s.hscale << 14), h16 = s.height | (s.vscale << 14);
    f.insert(f.end(), {uint8_t(w16), uint8_t(w16 >> 8), uint8_t(h16), uint8_t(h16 >> 8)});
  }
  f.insert(f.end(), first.begin(), first.end());
  const uint32_t count = 1u << s.log2_partitions;
  for (uint32_t i = 0; i + 1 < count; ++i) {
    const uint32_t size = s.partition_sizes[i];
    f.insert(f.end(), {uint8_t(size), uint8_t(size >> 8), uint8_t(size >> 16)});
  }
  uint8_t fill = 0x31;
  for (uint32_t i = 0; i < count; ++i)
    for (uint32_t k = 0; k < s.partition_sizes[i]; ++k) f.push_back(fill++);
  return f;
}

// The header must say what the frame says and the decoder state must read the tail back.
void check_synth(const Synth& s, const std::vector<uint8_t>& f, const Gen8Vp8Header& h, const char* what) {
  bool ok = h.key_frame == s.key && h.show_frame == s.show && h.version == s.version && h.segmentation == s.segmentation &&
            h.update_map == (s.segmentation && s.update_map) && h.update_data == (s.segmentation && s.update_data) &&
            h.simple_filter == s.simple_filter && h.filter_level == s.filter_level && h.sharpness == s.sharpness &&
            h.lf_delta_enabled == s.lf_adj && h.log2_partitions == s.log2_partitions && h.q_index == s.q_index &&
            h.mb_no_coeff_skip == s.skip && h.prob_skip_false == (s.skip ? s.prob_skip : 0) && h.refresh_entropy == s.refresh_entropy;
  for (int i = 0; i < 5; ++i) ok &= h.q_delta[i] == s.q_delta[i];
  if (s.key) {
    ok &= h.persistent.width == s.width && h.persistent.height == s.height && h.persistent.horizontal_scale == s.hscale &&
          h.persistent.vertical_scale == s.vscale && h.color_space == s.color_space && h.clamping_type == s.clamping &&
          h.refresh_golden && h.refresh_alt && h.refresh_last && h.header_bytes == 10;
  } else {
    ok &= h.refresh_golden == s.refresh_golden && h.refresh_alt == s.refresh_alt && h.refresh_last == s.refresh_last &&
          h.copy_to_golden == (s.refresh_golden ? 0 : s.copy_golden) && h.copy_to_alt == (s.refresh_alt ? 0 : s.copy_alt) &&
          h.sign_bias_golden == s.sign_golden && h.sign_bias_alt == s.sign_alt && h.prob_intra == s.prob_intra &&
          h.prob_last == s.prob_last && h.prob_golden == s.prob_golden && h.header_bytes == 3;
  }
  // The partitions where the writer put them.
  const uint32_t count = 1u << s.log2_partitions;
  uint32_t at = h.partition0_end + 3 * (count - 1);
  for (uint32_t i = 0; i < count; ++i) {
    ok &= h.partition_offset[i] == at && h.partition_size[i] == s.partition_sizes[i];
    at += s.partition_sizes[i];
  }
  ok &= at == f.size() && h.partition0_end == h.header_bytes + ((f[0] | (f[1] << 8) | (uint32_t(f[2]) << 16)) >> 5);
  // The tail, from the hand-over state.
  ResumedReader r(f, h.next_bit, h.window, h.range);
  bool tail = h.range >= 128;
  for (uint32_t i = 0; i < kTailBits; ++i) tail &= r.bit(tail_prob(i)) == tail_bit(i);
  if (!ok || !tail) printf("  synthetic %s: fields %d tail %d\n", what, ok, tail);
  CHECK(ok && tail);
  // The BSD object's view: partition 0 from the byte of the next bit.
  Gen8Vp8Partitions t;
  CHECK(gen8_vp8_partitions_from_header(h, &t));
  CHECK(t.offset[0] == h.next_bit / 8 && t.bool_count == h.next_bit % 8 && t.first_mb_bit == h.next_bit % 8 && t.bool_value == h.window &&
        t.bool_range == h.range && t.size[0] == h.partition0_end - h.next_bit / 8 + 1);
  for (uint32_t i = 0; i < count; ++i) CHECK(t.offset[i + 1] == h.partition_offset[i] && t.size[i + 1] == h.partition_size[i] + 1);
}

void test_parse_synthetic() {
  Gen8Vp8Stream stream;
  Gen8Vp8Header h;
  // An inter frame first: refused.
  Synth inter0;
  inter0.key = false;
  CHECK(!gen8_vp8_parse(view(synth(inter0)), stream, &h));

  // A key frame with everything: segmentation with absolute values and tree probabilities, loop-filter deltas, quantiser deltas,
  // coefficient updates, eight partitions, scaling bits, version 2.
  Synth k;
  k.version = 2;
  k.width = 1000;
  k.height = 600;
  k.hscale = 2;
  k.vscale = 1;
  k.color_space = true;
  k.segmentation = k.update_map = k.update_data = k.segment_absolute = true;
  const int sq[4] = {10, -5, 127, 0}, sf[4] = {63, 0, -20, 7};
  for (int i = 0; i < 4; ++i) k.segment_quant[i] = sq[i], k.segment_filter[i] = sf[i];
  k.tree_probs[0] = 30;
  k.tree_probs[2] = 200;
  k.simple_filter = true;
  k.filter_level = 63;
  k.sharpness = 7;
  k.lf_adj = k.lf_update = true;
  k.ref_delta_sent[0] = k.ref_delta_sent[2] = k.mode_delta_sent[1] = k.mode_delta_sent[3] = true;
  k.ref_delta[0] = -63;
  k.ref_delta[2] = 12;
  k.mode_delta[1] = 5;
  k.mode_delta[3] = -1;
  k.log2_partitions = 3;
  k.partition_sizes = {3, 0, 7, 1, 2, 9, 4, 6};
  k.q_index = 127;
  const int qd[5] = {15, -15, 3, -1, 8};
  for (int i = 0; i < 5; ++i) k.q_delta[i] = qd[i];
  k.coef_updates = {{0, 9}, {100, 200}, {1055, 1}, {537, 128}};
  k.refresh_entropy = false;   // the updates hold for this frame only
  std::vector<uint8_t> f = synth(k);
  CHECK(gen8_vp8_parse(view(f), stream, &h));
  check_synth(k, f, h, "key frame");
  const Gen8Vp8Persistent& p = h.persistent;
  for (int i = 0; i < 4; ++i) CHECK(p.segment_quant[i] == sq[i] && p.segment_filter[i] == sf[i]);
  CHECK(p.segment_absolute && p.segment_tree_probs[0] == 30 && p.segment_tree_probs[1] == 255 && p.segment_tree_probs[2] == 200);
  CHECK(p.ref_lf_delta[0] == -63 && p.ref_lf_delta[1] == 0 && p.ref_lf_delta[2] == 12 && p.mode_lf_delta[1] == 5 && p.mode_lf_delta[3] == -1);
  CHECK(h.probs.coef[0] == 9 && h.probs.coef[100] == 200 && h.probs.coef[1055] == 1 && h.probs.coef[537] == 128 &&
        h.probs.coef[1] == vp8_tables::kCoefDefault[1]);
  CHECK(h.probs.mv[0][0] == vp8_tables::kMvDefault[0] && h.probs.y_mode[0] == vp8_tables::kYModeDefault[0]);
  // The engine's picture state: absolute segment values, the factors of RFC 6386 14.1.
  Gen8Vp8Picture pic;
  CHECK(gen8_vp8_picture_from_header(h, &pic));
  CHECK(pic.width_mbs == 63 && pic.height_mbs == 38 && pic.key_frame && pic.segmentation && pic.update_mb_segment_map &&
        pic.segment_stream_out && !pic.segment_stream_in && pic.simple_filter && pic.bilinear_mc && !pic.chroma_full_pixel &&
        pic.log2_partitions == 3 && pic.sharpness == 7 && pic.mode_ref_lf_delta && pic.mb_no_coeff_skip && pic.prob_skip_false == 77);
  CHECK(pic.filter_level[0] == 63 && pic.filter_level[1] == 0 && pic.filter_level[2] == 0 && pic.filter_level[3] == 7);
  {
    const auto dc = [](int q) { return vp8_tables::kDcQuant[q < 0 ? 0 : q > 127 ? 127 : q]; };
    const auto ac = [](int q) { return vp8_tables::kAcQuant[q < 0 ? 0 : q > 127 ? 127 : q]; };
    for (int seg = 0; seg < 4; ++seg) {
      const int q = sq[seg] < 0 ? 0 : sq[seg];
      const uint32_t y2ac = ac(q + 3) * 155 / 100;
      CHECK(pic.quant[seg][0] == dc(q + 15) && pic.quant[seg][1] == ac(q) && pic.quant[seg][2] == std::min<uint32_t>(dc(q - 1), 132) &&
            pic.quant[seg][3] == ac(q + 8) && pic.quant[seg][4] == 2 * dc(q - 15) && pic.quant[seg][5] == std::max<uint32_t>(y2ac, 8));
    }
  }
  gen8_vp8_commit(h, &stream);
  CHECK(stream.persistent.have_key && stream.probs.coef[0] == vp8_tables::kCoefDefault[0]);   // not refreshed: the defaults

  // An inter frame: the segment values and deltas carry over, refreshes and copies, sign biases, mode and mv probabilities,
  // segmentation kept without a new map (streamed in), relative quantisers.
  Synth a;
  a.key = false;
  a.show = false;
  a.version = 3;
  a.segmentation = true;
  a.lf_adj = true;   // no update: the key frame's deltas stay
  a.refresh_golden = false;
  a.copy_golden = 2;
  a.refresh_alt = true;
  a.refresh_last = false;
  a.sign_golden = true;
  a.y_mode[0] = 1;
  a.y_mode[1] = 2;
  a.y_mode[2] = 3;
  a.y_mode[3] = 4;
  a.mv_updates = {{0, 0}, {18, 100}, {37, 127}, {20, 1}};
  a.coef_updates = {{5, 66}};
  a.skip = false;
  a.log2_partitions = 1;
  a.partition_sizes = {4, 4};
  a.q_index = 10;
  f = synth(a);
  CHECK(gen8_vp8_parse(view(f), stream, &h));
  check_synth(a, f, h, "inter frame");
  CHECK(h.persistent.segment_quant[2] == 127 && h.persistent.ref_lf_delta[0] == -63 && h.persistent.width == 1000);
  CHECK(h.probs.y_mode[0] == 1 && h.probs.y_mode[3] == 4 && h.probs.uv_mode[0] == vp8_tables::kUvModeDefault[0]);
  CHECK(h.probs.mv[0][0] == 1 && h.probs.mv[0][18] == 200 && h.probs.mv[1][18] == 254 && h.probs.mv[1][1] == 2 &&
        h.probs.mv[0][1] == vp8_tables::kMvDefault[1]);
  CHECK(h.probs.coef[5] == 66 && h.probs.coef[0] == vp8_tables::kCoefDefault[0]);
  CHECK(gen8_vp8_picture_from_header(h, &pic));
  CHECK(!pic.key_frame && pic.segment_stream_in && !pic.segment_stream_out && !pic.update_mb_segment_map && pic.golden_sign_bias &&
        !pic.altref_sign_bias && pic.chroma_full_pixel && pic.bilinear_mc && pic.prob_skip_false == 0 && pic.prob_intra == 60 &&
        pic.prob_last == 140 && pic.prob_golden == 90 && pic.mv_probs[1][18] == 254 && pic.y_mode_probs[2] == 3);
  CHECK(pic.ref_lf_delta[0] == -63 && pic.mode_lf_delta[1] == 5);
  // Absolute segment values: segment 2's quantiser is 127 whatever the frame's index.
  CHECK(pic.quant[2][1] == vp8_tables::kAcQuant[127] && pic.quant[3][1] == vp8_tables::kAcQuant[0]);
  gen8_vp8_commit(h, &stream);
  CHECK(stream.probs.coef[5] == 66 && stream.probs.y_mode[0] == 1);   // refreshed

  // Relative segment values, version 1 (bilinear, not full pixel), versions 4 to 7 decode as 0, no segmentation.
  Synth r = a;
  r.show = true;
  r.version = 1;
  r.segmentation = true;
  r.update_data = true;
  r.segment_absolute = false;
  r.segment_quant[0] = -50;
  r.segment_filter[0] = -30;
  r.q_index = 30;
  r.filter_level = 10;
  r.mv_updates.clear();
  r.coef_updates.clear();
  r.y_mode[0] = -1;
  r.refresh_entropy = false;
  f = synth(r);
  CHECK(gen8_vp8_parse(view(f), stream, &h));
  check_synth(r, f, h, "relative segments");
  CHECK(gen8_vp8_picture_from_header(h, &pic));
  CHECK(pic.quant[0][1] == vp8_tables::kAcQuant[0] && pic.quant[1][1] == vp8_tables::kAcQuant[30] && pic.filter_level[0] == 0 &&
        pic.filter_level[1] == 10 && pic.bilinear_mc && !pic.chroma_full_pixel);
  gen8_vp8_commit(h, &stream);
  CHECK(stream.probs.y_mode[0] == 1);   // restored (it was not changed)
  for (uint32_t version : {4u, 7u}) {
    Synth v;
    v.version = version;
    f = synth(v);
    CHECK(gen8_vp8_parse(view(f), stream, &h));
    check_synth(v, f, h, "version");
    CHECK(gen8_vp8_picture_from_header(h, &pic) && !pic.bilinear_mc && !pic.chroma_full_pixel && !pic.segmentation);
    for (int seg = 0; seg < 4; ++seg) CHECK(pic.filter_level[seg] == 20 && pic.quant[seg][1] == vp8_tables::kAcQuant[40]);
  }
  // A key frame resets what the earlier frames changed.
  gen8_vp8_commit(h, &stream);
  CHECK(stream.probs.y_mode[0] == vp8_tables::kYModeDefault[0] && stream.persistent.segment_quant[0] == 0 &&
        stream.persistent.ref_lf_delta[0] == 0);
  // Copies to golden from last (1) and to altref from golden (2); two and four partitions.
  for (uint32_t parts : {1u, 2u}) {
    Synth c;
    c.key = false;
    c.copy_golden = 1;
    c.copy_alt = 2;
    c.log2_partitions = parts;
    c.partition_sizes = {1, 2, 3, 4};
    c.sign_alt = true;
    f = synth(c);
    CHECK(gen8_vp8_parse(view(f), stream, &h));
    check_synth(c, f, h, "copies");
  }
  // Copy value 3 is not VP8.
  Synth bad;
  bad.key = false;
  bad.copy_golden = 3;
  CHECK(!gen8_vp8_parse(view(synth(bad)), stream, &h));
  // Too large for the engine: read, but no picture state.
  Synth big;
  big.width = 4112;
  f = synth(big);
  CHECK(gen8_vp8_parse(view(f), stream, &h) && !gen8_vp8_picture_from_header(h, &pic));
  big.width = 4096;
  big.height = 4096;
  f = synth(big);
  CHECK(gen8_vp8_parse(view(f), stream, &h) && gen8_vp8_picture_from_header(h, &pic) && pic.width_mbs == 256 && pic.height_mbs == 256);
  // Refusals of the uncompressed chunk: a start code wrong, zero sizes, a first partition longer than the frame or of size 0, a
  // partition size table cut short, a partition longer than what is left.
  Synth z;
  std::vector<uint8_t> g = synth(z);
  std::vector<uint8_t> x = g;
  x[4] = 0x02;
  CHECK(!gen8_vp8_parse(view(x), stream, &h));
  x = g;
  x[6] = x[7] = 0;
  CHECK(!gen8_vp8_parse(view(x), stream, &h));
  x = g;
  x[0] = x[1] = x[2] = 0;   // key, version 0, hidden, first partition 0
  CHECK(!gen8_vp8_parse(view(x), stream, &h));
  x = g;
  x[2] = 0xff;
  CHECK(!gen8_vp8_parse(view(x), stream, &h));
  Synth parts;
  parts.log2_partitions = 2;
  parts.partition_sizes = {2, 2, 2, 2};
  g = synth(parts);
  CHECK(gen8_vp8_parse(view(g), stream, &h));
  const uint32_t table = h.partition0_end;
  x = g;
  x[table] = 200;   // the first token partition longer than the frame
  CHECK(!gen8_vp8_parse(view(x), stream, &h));
  x.assign(g.begin(), g.begin() + table + 4);   // the size table cut
  CHECK(!gen8_vp8_parse(view(x), stream, &h));
}

// Every frame of a file read in order: the header against the frame's own partition table, the sizes against the manifest.
uint32_t parse_file(const char* name, uint32_t width, uint32_t height, bool* resized = nullptr) {
  const std::vector<std::vector<uint8_t>> frames = ivf_frames(name);
  CHECK(!frames.empty());
  Gen8Vp8Stream stream;
  Gen8Vp8Header h;
  uint32_t shown = 0;
  bool first = true;
  for (const std::vector<uint8_t>& f : frames) {
    if (!gen8_vp8_parse(view(f), stream, &h)) {
      printf("  %s: a frame not read\n", name);
      CHECK(false);
      return shown;
    }
    if (first) CHECK(h.key_frame && h.persistent.width == width && h.persistent.height == height);
    if (resized && (h.persistent.width != width || h.persistent.height != height)) *resized = true;
    first = false;
    const uint32_t first_size = (f[0] | (f[1] << 8) | (uint32_t(f[2]) << 16)) >> 5;
    CHECK(h.partition0_end == h.header_bytes + first_size && h.next_bit / 8 <= h.partition0_end && h.range >= 128);
    const uint32_t count = 1u << h.log2_partitions;
    uint64_t at = h.partition0_end + 3 * (count - 1);
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t size = i + 1 < count ? f[h.partition0_end + 3 * i] | (f[h.partition0_end + 3 * i + 1] << 8) |
                                                (uint32_t(f[h.partition0_end + 3 * i + 2]) << 16)
                                          : uint32_t(f.size() - at);
      CHECK(h.partition_offset[i] == at && h.partition_size[i] == size);
      at += size;
    }
    CHECK(at == f.size());
    Gen8Vp8Picture pic;
    Gen8Vp8Partitions t;
    CHECK(gen8_vp8_picture_from_header(h, &pic) && gen8_vp8_partitions_from_header(h, &t));
    gen8_vp8_commit(h, &stream);
    shown += h.show_frame;
  }
  return shown;
}

void test_parse_files() {
  const struct {
    const char* name;
    uint32_t width, height;
  } files[] = {{"vp8_intra.ivf", 64, 48},     {"vp8_inter.ivf", 80, 64},        {"vp8_odd.ivf", 33, 17},          {"vp8_parts.ivf", 48, 144},
               {"vp8_parts2.ivf", 48, 80},    {"vp8_sharp.ivf", 64, 48},        {"vp8_lowq.ivf", 48, 32},         {"vp8_highq.ivf", 64, 48},
               {"vp8_profile1.ivf", 80, 64},  {"vp8_profile2.ivf", 80, 64},     {"vp8_profile3.ivf", 80, 64},     {"vp8_profile3_rt.ivf", 96, 80},
               {"vp8_profile1_rt.ivf", 96, 80}, {"vp8_arf.ivf", 64, 48},        {"vp8_segments.ivf", 96, 80},     {"vp8_errres.ivf", 64, 48},
               {"vp8_keys.ivf", 64, 48},      {"vp8_noise.ivf", 64, 48},        {"vp8_resize.ivf", 33, 17}};
  for (const auto& file : files) (void)parse_file(file.name, file.width, file.height);
  bool resized = false;
  (void)parse_file("vp8_resize.ivf", 33, 17, &resized);
  CHECK(resized);
  // What the files exercise: hidden frames, segmentation, several partitions.
  bool hidden = false, segmented = false, partitions = false;
  for (const char* name : {"vp8_arf.ivf", "vp8_segments.ivf", "vp8_parts.ivf", "vp8_parts2.ivf"}) {
    Gen8Vp8Stream stream;
    Gen8Vp8Header h;
    for (const std::vector<uint8_t>& f : ivf_frames(name)) {
      if (!gen8_vp8_parse(view(f), stream, &h)) break;
      hidden |= !h.show_frame;
      segmented |= h.segmentation;
      partitions |= h.log2_partitions > 0;
      gen8_vp8_commit(h, &stream);
    }
  }
  CHECK(hidden && segmented && partitions);
}

// Every truncation and every bit flip of a key and an inter frame: no crash, and what is read stays inside the frame.
void test_parse_damaged() {
  const std::vector<std::vector<uint8_t>> frames = ivf_frames("vp8_parts.ivf");
  CHECK(frames.size() >= 2);
  if (frames.size() < 2) return;
  Gen8Vp8Stream stream;
  Gen8Vp8Header h;
  CHECK(gen8_vp8_parse(view(frames[0]), stream, &h));
  Gen8Vp8Stream after_key = stream;
  gen8_vp8_commit(h, &after_key);
  uint32_t read = 0, refused = 0;
  const auto check_inside = [&](const std::vector<uint8_t>& f, const Gen8Vp8Stream& s) {
    if (!gen8_vp8_parse(view(f), s, &h)) {
      ++refused;
      return;
    }
    ++read;
    const uint32_t count = 1u << h.log2_partitions;
    bool inside = h.partition0_end <= f.size() && h.next_bit / 8 <= h.partition0_end;
    for (uint32_t i = 0; i < count; ++i) inside &= uint64_t{h.partition_offset[i]} + h.partition_size[i] <= f.size();
    CHECK(inside);
    Gen8Vp8Picture pic;
    Gen8Vp8Partitions t;
    (void)gen8_vp8_picture_from_header(h, &pic);
    (void)gen8_vp8_partitions_from_header(h, &t);
  };
  for (int k = 0; k < 2; ++k) {
    const std::vector<uint8_t>& frame = frames[k];
    const Gen8Vp8Stream& s = k == 0 ? stream : after_key;
    for (size_t n = 0; n < frame.size(); ++n) check_inside(std::vector<uint8_t>(frame.begin(), frame.begin() + n), s);
    for (size_t bit = 0; bit < frame.size() * 8 && bit < 4096; ++bit) {
      std::vector<uint8_t> x = frame;
      x[bit / 8] ^= uint8_t(1u << (bit % 8));
      check_inside(x, s);
    }
  }
  printf("  damaged frames: %u read, %u refused\n", read, refused);
  CHECK(read > 0 && refused > 0);
}

// ---------------------------------------------------------------- the media model

uint8_t pattern(uint32_t frame, uint32_t plane, uint32_t x, uint32_t y) { return uint8_t(frame * 37 + plane * 101 + x * 3 + y * 7 + (x ^ y)); }

std::vector<uint8_t> expected_i420(uint32_t frame, uint32_t width, uint32_t height) {
  std::vector<uint8_t> out;
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) out.push_back(pattern(frame, 0, x, y));
  for (uint32_t p = 1; p <= 2; ++p)
    for (uint32_t y = 0; y < (height + 1) / 2; ++y)
      for (uint32_t x = 0; x < (width + 1) / 2; ++x) out.push_back(pattern(frame, p, x, y));
  return out;
}

std::vector<uint8_t> frame_bytes(const VideoFrame& f) {
  std::vector<uint8_t> bytes;
  for (uint32_t p = 0; p < f.format.plane_count(); ++p) {
    const uint32_t row = f.format.pixel_format == PixelFormat::Bgra8888 ? f.format.width * 4 : f.format.plane_width(p);
    for (uint32_t y = 0; y < f.format.plane_height(p); ++y)
      bytes.insert(bytes.end(), f.plane[p] + uint64_t{y} * f.stride[p], f.plane[p] + uint64_t{y} * f.stride[p] + row);
  }
  return bytes;
}

class MediaModel {
 public:
  explicit MediaModel(FakeIntelGen8Gpu& gpu) : gpu_(gpu) {
    gpu_.media = [this](uint32_t engine, uint64_t at, uint32_t n) { return command(engine, at, n); };
  }
  ~MediaModel() { gpu_.media = nullptr; }

  // A new stream (a new session, or after reset): the model's own reading and reference bookkeeping start again.
  void restart() {
    std::lock_guard<std::mutex> g(m_);
    stream_ = Gen8Vp8Stream{};
    last_ = golden_ = alt_ = -1;
  }
  std::atomic<bool> hang{false};
  std::atomic<uint32_t> error_status{0};
  std::atomic<uint32_t> pictures{0}, vcs1_pictures{0};
  std::atomic<int> last_picture{-1};   // the frame number the last picture got
  std::vector<std::string> problems() {
    std::lock_guard<std::mutex> g(m_);
    return problems_;
  }

 private:
  void problem(const std::string& text) {
    if (problems_.size() < 20) problems_.push_back(text);
  }
  uint32_t dword(uint64_t at, uint32_t i) {
    uint32_t v = 0;
    if (!gpu_.read32(at + 4 * i, &v)) problem("command not mapped");
    return v;
  }
  uint64_t address(uint64_t at, uint32_t i) { return dword(at, i) | (uint64_t{dword(at, i + 1)} << 32); }
  bool mapped(uint64_t a) const { return a != 0 && gpu_.gtt.host(a) != nullptr; }

  bool command(uint32_t engine, uint64_t at, uint32_t n) {
    std::lock_guard<std::mutex> g(m_);
    const uint32_t dw0 = dword(at, 0);
    switch (dw0) {
      case 0x70000003u: {   // MFX_PIPE_MODE_SELECT: VP8, decode, one output, long format
        b_ = Batch{};
        b_.mode = dword(at, 1);
        if ((b_.mode & 0x1F) != 5 || ((b_.mode >> 8) & 3) == 0 || ((b_.mode >> 8) & 3) == 3 || (b_.mode & (1u << 17)) == 0)
          problem("pipe mode " + FakeIntelGen8Gpu::hex(b_.mode));
        if (hang.load()) return false;
        b_.order += "P";
        return true;
      }
      case 0x70010004u: {   // MFX_SURFACE_STATE: NV12, Y-tiled
        const uint32_t dw2 = dword(at, 2), dw3 = dword(at, 3);
        b_.height = (dw2 >> 18) + 1;
        b_.width = ((dw2 >> 4) & 0x3FFF) + 1;
        b_.pitch = ((dw3 >> 3) & 0x1FFFF) + 1;
        b_.cb = dword(at, 4);
        if ((dw3 >> 28) != 4 || (dw3 & (1u << 27)) == 0 || (dw3 & 3u) != 3u || b_.pitch % 128 != 0 || b_.cb % 32 != 0 || b_.cb < b_.height)
          problem("surface " + FakeIntelGen8Gpu::hex(dw3));
        b_.order += "S";
        return true;
      }
      case 0x7002003bu:   // MFX_PIPE_BUF_ADDR_STATE
        b_.pre = address(at, 1);
        b_.post = address(at, 4);
        b_.intra_row = address(at, 13);
        b_.deblocking_row = address(at, 16);
        for (uint32_t i = 0; i < 3; ++i) b_.refs[i] = address(at, 19 + 2 * i);
        b_.order += "B";
        return true;
      case 0x70030018u:   // MFX_IND_OBJ_BASE_ADDR_STATE
        b_.bitstream = address(at, 1);
        b_.bitstream_end = address(at, 4);
        b_.order += "I";
        return true;
      case 0x70040008u:   // MFX_BSP_BUF_BASE_ADDR_STATE
        if (!mapped(address(at, 1)) || !mapped(address(at, 4))) problem("BSD/MPC or MPR row store");
        b_.order += "X";
        return true;
      case 0x74000024u:   // MFX_VP8_PIC_STATE
        for (uint32_t i = 0; i < 38; ++i) b_.pic[i] = dword(at, i);
        b_.order += "V";
        return true;
      case 0x74280014u:
        b_.order += "D";
        return bsd(engine, at);
      default:
        problem("unexpected media command " + FakeIntelGen8Gpu::hex(dw0) + " length " + std::to_string(n));
        return true;
    }
  }

  bool bsd(uint32_t engine, uint64_t at) {
    uint32_t d[22];
    for (uint32_t i = 0; i < 22; ++i) d[i] = dword(at, i);
    const uint32_t log2 = (d[1] >> 4) & 3, count = 1u << log2;
    // The frame: up to the end of the last token partition (its size is one more than its bytes).
    const uint64_t frame_bytes = uint64_t{d[4 + 2 * count]} + d[3 + 2 * count] - 1;
    if (!mapped(b_.bitstream) || frame_bytes > b_.bitstream_end - b_.bitstream || frame_bytes == 0 || frame_bytes > (1u << 20)) {
      problem("bitstream bound");
      return true;
    }
    std::vector<uint8_t> f(frame_bytes);
    for (uint64_t i = 0; i < frame_bytes; ++i) {
      uint8_t* p = gpu_.gtt.host(b_.bitstream + i);
      if (!p) {
        problem("bitstream not mapped");
        return true;
      }
      f[i] = *p;
    }
    Gen8Vp8Header h;
    if (!gen8_vp8_parse(view(f), stream_, &h)) {
      problem("the bitstream buffer does not hold a frame the model can read");
      return true;
    }
    if (b_.order != "PSBIXVD") problem("order " + b_.order);
    // Pipe mode: post-deblocking exactly when a filter level in use is not 0.
    Gen8Vp8Picture want;
    if (!gen8_vp8_picture_from_header(h, &want)) problem("frame too large");
    bool filtered = false;
    for (uint32_t s = 0; s < (h.segmentation ? 4u : 1u); ++s) filtered |= want.filter_level[s] != 0;
    const uint64_t output = filtered ? b_.post : b_.pre;
    if (((b_.mode >> 9) & 1) != uint32_t(filtered) || !mapped(output) || b_.pre != b_.post) problem("output");
    if (b_.width != want.width_mbs * 16 || b_.height != want.height_mbs * 16) problem("surface size");
    check_picture(h, f);
    // Partitions: partition 0 from the byte holding the next bit, the token partitions where the frame's table puts them.
    const uint32_t first_size = (f[0] | (f[1] << 8) | (uint32_t(f[2]) << 16)) >> 5;
    const uint32_t p0_end = h.header_bytes + first_size;
    if (((d[1] >> 16) & 31) != h.next_bit % 8 || (d[1] & 7) != h.next_bit % 8 || ((d[1] >> 8) & 255) != h.range || (d[2] >> 24) != h.window ||
        d[4] != h.next_bit / 8 || d[3] != p0_end - h.next_bit / 8 + 1 || log2 != h.log2_partitions || d[21] != 0)
      problem("partition 0");
    uint64_t pos = uint64_t{p0_end} + 3 * (count - 1);
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t size = i + 1 < count ? f[p0_end + 3 * i] | (f[p0_end + 3 * i + 1] << 8) | (uint32_t(f[p0_end + 3 * i + 2]) << 16)
                                          : uint32_t(f.size() - pos);
      if (d[6 + 2 * i] != pos || d[5 + 2 * i] != size + 1) problem("token partition " + std::to_string(i));
      pos += size;
    }
    for (uint32_t i = count + 1; i < 9; ++i)
      if (d[3 + 2 * i] != 0 || d[4 + 2 * i] != 0) problem("a partition the frame does not have");
    // References: each holds the frame the model's bookkeeping expects.
    if (!h.key_frame) {
      const int expect[3] = {last_, golden_, alt_};
      for (uint32_t i = 0; i < 3; ++i) {
        const auto it = content_.find(b_.refs[i]);
        if (it == content_.end() || it->second != expect[i]) problem("reference " + std::to_string(i));
        if (b_.refs[i] == output) problem("the frame decodes over one of its references");
      }
    }
    // The picture: the pattern of the next frame number, luma then interleaved chroma.
    const int number = next_number_++;
    for (uint32_t y = 0; y < b_.height; ++y)
      for (uint32_t x = 0; x < b_.width; ++x) put(output, x, y, pattern(uint32_t(number), 0, x, y));
    for (uint32_t y = 0; y < b_.height / 2; ++y)
      for (uint32_t x = 0; x < b_.width / 2; ++x) {
        put(output, 2 * x, b_.cb + y, pattern(uint32_t(number), 1, x, y));
        put(output, 2 * x + 1, b_.cb + y, pattern(uint32_t(number), 2, x, y));
      }
    content_[output] = number;
    last_picture = number;
    // RFC 6386 9.7 and 9.8 by frame number: copies (to altref, then golden), then refreshes.
    if (h.key_frame) {
      last_ = golden_ = alt_ = number;
    } else {
      if (h.copy_to_alt == 1) alt_ = last_;
      if (h.copy_to_alt == 2) alt_ = golden_;
      if (h.copy_to_golden == 1) golden_ = last_;
      if (h.copy_to_golden == 2) golden_ = alt_;
      if (h.refresh_golden) golden_ = number;
      if (h.refresh_alt) alt_ = number;
      if (h.refresh_last) last_ = number;
    }
    gen8_vp8_commit(h, &stream_);
    ++pictures;
    if (engine == 2) ++vcs1_pictures;
    gpu_.regs.poke(0x12000 + 0x800, error_status.load());
    gpu_.regs.poke(0x1c000 + 0x800, error_status.load());
    return true;
  }

  // MFX_VP8_PIC_STATE against the header, with the dequantisation factors of RFC 6386 14.1 computed here.
  void check_picture(const Gen8Vp8Header& h, const std::vector<uint8_t>& f) {
    (void)f;
    const uint32_t* p = b_.pic;
    const Gen8Vp8Persistent& s = h.persistent;
    const uint32_t mbw = (s.width + 15) / 16, mbh = (s.height + 15) / 16;
    if (p[1] != (((mbh - 1) << 16) | (mbw - 1))) problem("picture size");
    const bool seg = h.segmentation, map = seg && h.update_map;
    const uint32_t dw2 = (uint32_t(h.log2_partitions) << 24) | (uint32_t(h.sharpness) << 16) | (uint32_t(!h.key_frame && h.sign_bias_alt) << 13) |
                         (uint32_t(!h.key_frame && h.sign_bias_golden) << 12) | (uint32_t(h.lf_delta_enabled) << 11) |
                         (uint32_t(h.mb_no_coeff_skip) << 10) | (uint32_t(map) << 9) | (uint32_t(seg) << 8) | (uint32_t(seg && !map) << 7) |
                         (uint32_t(map) << 6) | (uint32_t(h.key_frame) << 5) | (uint32_t(h.simple_filter) << 4) | (uint32_t(h.version == 3) << 1) |
                         uint32_t(h.version != 0 && h.version <= 3);
    if (p[2] != dw2) problem("picture flags " + FakeIntelGen8Gpu::hex(p[2]) + " instead of " + FakeIntelGen8Gpu::hex(dw2));
    for (uint32_t i = 0; i < 4; ++i) {
      int q = h.q_index, level = h.filter_level;
      if (seg) {
        q = s.segment_absolute ? s.segment_quant[i] : q + s.segment_quant[i];
        level = s.segment_absolute ? s.segment_filter[i] : level + s.segment_filter[i];
      }
      q = std::min(std::max(q, 0), 127);
      level = std::min(std::max(level, 0), 63);
      if (((p[3] >> (8 * i)) & 63) != uint32_t(level)) problem("filter level");
      const auto dc = [&](int delta) { return uint32_t(vp8_tables::kDcQuant[std::min(std::max(q + delta, 0), 127)]); };
      const auto ac = [&](int delta) { return uint32_t(vp8_tables::kAcQuant[std::min(std::max(q + delta, 0), 127)]); };
      const uint32_t y1 = (ac(0) << 16) | dc(h.q_delta[0]);
      const uint32_t uv = (ac(h.q_delta[4]) << 16) | std::min(dc(h.q_delta[3]), 132u);
      const uint32_t y2 = (std::max(ac(h.q_delta[2]) * 155 / 100, 8u) << 16) | (2 * dc(h.q_delta[1]));
      if (p[4 + 3 * i] != y1 || p[5 + 3 * i] != uv || p[6 + 3 * i] != y2) problem("quantisers of segment " + std::to_string(i));
    }
    // The coefficient probabilities in their buffer.
    const uint64_t probs = p[16] | (uint64_t{p[17]} << 32);
    bool same = mapped(probs) && probs % 64 == 0;
    for (uint32_t i = 0; same && i < kGen8Vp8CoefProbBytes; ++i) {
      const uint8_t* b = gpu_.gtt.host(probs + i);
      same = b && *b == h.probs.coef[i];
    }
    if (!same) problem("coefficient probabilities");
    if (p[19] != (s.segment_tree_probs[0] | (s.segment_tree_probs[1] << 8) | (uint32_t(s.segment_tree_probs[2]) << 16))) problem("tree probabilities");
    if (p[20] != ((uint32_t(h.mb_no_coeff_skip ? h.prob_skip_false : 0) << 24) | (uint32_t(h.prob_intra) << 16) | (uint32_t(h.prob_last) << 8) | h.prob_golden))
      problem("probabilities");
    if (p[21] != (h.probs.y_mode[0] | (h.probs.y_mode[1] << 8) | (h.probs.y_mode[2] << 16) | (uint32_t(h.probs.y_mode[3]) << 24)) ||
        p[22] != (h.probs.uv_mode[0] | (h.probs.uv_mode[1] << 8) | (uint32_t(h.probs.uv_mode[2]) << 16)))
      problem("mode probabilities");
    for (uint32_t c = 0; c < 2; ++c)
      for (uint32_t i = 0; i < 19; ++i)
        if (((p[23 + 5 * c + i / 4] >> (8 * (i % 4))) & 255) != h.probs.mv[c][i]) problem("mv probabilities");
    for (uint32_t i = 0; i < 4; ++i)
      if (((p[33] >> (8 * i)) & 127) != (uint32_t(s.ref_lf_delta[i]) & 127) || ((p[34] >> (8 * i)) & 127) != (uint32_t(s.mode_lf_delta[i]) & 127))
        problem("loop-filter deltas");
    const uint64_t map_address = p[35] | (uint64_t{p[36]} << 32);
    if (seg != (map_address != 0) || (seg && !mapped(map_address))) problem("segmentation map");
    // A key frame without a new map starts every macroblock in segment 0.
    if (seg && h.key_frame && !h.update_map) {
      const uint8_t* b = gpu_.gtt.host(map_address);
      if (!b || *b != 0) problem("segmentation map not cleared");
    }
    if (seg && map) {
      uint8_t* b = gpu_.gtt.host(map_address);
      if (b) *b = 0x5a;   // what an engine streaming out would leave
    }
  }

  void put(uint64_t surface, uint32_t x, uint32_t row, uint8_t value) {
    uint8_t* p = gpu_.gtt.host(surface + intel_mfx::y_tile_offset(b_.pitch, x, row));
    if (!p) {
      problem("surface not mapped");
      return;
    }
    *p = value;
  }

  struct Batch {
    std::string order;
    uint32_t mode = 0, width = 0, height = 0, pitch = 0, cb = 0;
    uint64_t pre = 0, post = 0, intra_row = 0, deblocking_row = 0, refs[3] = {}, bitstream = 0, bitstream_end = 0;
    uint32_t pic[38] = {};
  };
  FakeIntelGen8Gpu& gpu_;
  std::mutex m_;
  std::vector<std::string> problems_;
  Gen8Vp8Stream stream_;
  std::map<uint64_t, int> content_;
  int last_ = -1, golden_ = -1, alt_ = -1, next_number_ = 0;
  Batch b_;
};

// ---------------------------------------------------------------- the board

struct Board {
  explicit Board(uint16_t id) : arena(512ull << 20), gpu(id), config(gpu.pci, PciAddress{0, 2, 0}) {
    platform.registers = &gpu.regs;
    platform.gtt = &gpu.gtt;
    platform.config = &config;
    platform.time = &gpu.rig.time;
    platform.allocator = &arena;
    platform.aperture_bytes = 256ull << 20;
    gt = IntelGen8Gt::create(*gen8_find_device(id), 0, platform, Gen8GtOptions{});
    ok = gt && gt->initialize() == MemStatus::Ok;
  }
  ~Board() {
    if (gt && gt->running()) (void)gt->stop();
  }
  drivertest::DmaArena arena;
  FakeIntelGen8Gpu gpu;
  IntelGen8PciConfig config;
  Gen8GtPlatform platform;
  UniquePointer<IntelGen8Gt> gt;
  bool ok = false;
};

DecoderConfig vp8_config(PixelFormat output = PixelFormat::I420) {
  DecoderConfig c;
  c.codec = VideoCodec::Vp8;
  c.output = output;
  return c;
}

IntelGen8Vp8Decoder* as_vp8(UniquePointer<IVideoDecoder>& d) { return static_cast<IntelGen8Vp8Decoder*>(d.get()); }

// One packet through the session; the picture's bytes (empty when none came out).
std::vector<uint8_t> decode(IVideoDecoder& d, const std::vector<uint8_t>& frame, int64_t pts, SubmitResult* result = nullptr,
                            VideoFrame* got = nullptr) {
  VideoPacket p;
  p.data = view(frame);
  p.pts_us = pts;
  const SubmitResult r = d.submit(p);
  if (result) *result = r;
  VideoFrame f;
  std::vector<uint8_t> bytes;
  if (d.receive(&f)) {
    CHECK(f.pts_us == pts);
    bytes = frame_bytes(f);
    if (got) *got = f;
  }
  return bytes;
}

// ---------------------------------------------------------------- session tests

// Every frame of a file: each shown one is the pattern the model wrote for it, at the size of the stream.
void play(IVideoDecoder& d, MediaModel& model, const char* name) {
  model.restart();
  d.reset();
  const std::vector<std::vector<uint8_t>> frames = ivf_frames(name);
  CHECK(!frames.empty());
  Gen8Vp8Stream stream;
  Gen8Vp8Header h;
  uint32_t shown = 0, matched = 0;
  int64_t pts = 0;
  for (const std::vector<uint8_t>& f : frames) {
    CHECK(gen8_vp8_parse(view(f), stream, &h));
    gen8_vp8_commit(h, &stream);
    SubmitResult r;
    VideoFrame got;
    const std::vector<uint8_t> bytes = decode(d, f, ++pts, &r, &got);
    CHECK(r == SubmitResult::Accepted);
    if (!h.show_frame) {
      CHECK(bytes.empty());
      continue;
    }
    ++shown;
    matched += bytes == expected_i420(uint32_t(model.last_picture.load()), h.persistent.width, h.persistent.height);
    CHECK(got.keyframe == h.key_frame && got.limited_range && got.format.width == h.persistent.width);
  }
  if (matched != shown) printf("  %s: %u of %u shown frames as written\n", name, matched, shown);
  CHECK(shown > 0 && matched == shown);
}

void test_device_and_files(uint16_t id) {
  Board b(id);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  {
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize() && device.can_decode(VideoCodec::Vp8) && strstr(device.engine_summary(), "VP8") != nullptr);
    CHECK((device.info().accelerated_decode_codecs & codec_mask(VideoCodec::Vp8)) != 0);
    DecoderConfig with_config = vp8_config();
    const uint8_t record[2] = {1, 2};
    with_config.codec_config = ConstByteView(record, 2);
    CHECK(!device.create_decoder(with_config));
    DecoderConfig wide = vp8_config();
    wide.width = 4112;
    CHECK(!device.create_decoder(wide));
    UniquePointer<IVideoDecoder> d = device.create_decoder(vp8_config());
    CHECK(d && d->codec() == VideoCodec::Vp8 && d->output_format().width == 0);
    if (!d) return;
    uint64_t frames = 0;
    for (const char* name : {"vp8_inter.ivf", "vp8_arf.ivf", "vp8_segments.ivf", "vp8_parts.ivf", "vp8_parts2.ivf", "vp8_odd.ivf",
                             "vp8_resize.ivf", "vp8_profile1.ivf", "vp8_profile3.ivf", "vp8_keys.ivf", "vp8_errres.ivf"}) {
      play(*d, model, name);
      frames += ivf_frames(name).size();
    }
    CHECK(as_vp8(d)->frames_decoded() == frames && as_vp8(d)->frames_failed() == 0 && model.pictures.load() == frames);
    CHECK(d->statistics().errors == 0 && d->statistics().packets == frames);

    // An empty packet repeats the last picture; a packet waits until received (Full).
    const std::vector<std::vector<uint8_t>> inter = ivf_frames("vp8_inter.ivf");
    model.restart();
    d->reset();
    const std::vector<uint8_t> first = decode(*d, inter[0], 1);
    CHECK(!first.empty());
    VideoFrame f;
    CHECK(decode(*d, {}, 2, nullptr, &f) == first && !f.keyframe);
    VideoPacket p;
    p.data = view(inter[1]);
    CHECK(d->submit(p) == SubmitResult::Accepted && d->submit(p) == SubmitResult::Full);
    CHECK(d->receive(&f) && !d->receive(&f));
    // After reset an inter frame is refused (no key frame), and so is junk; both counted.
    d->reset();
    model.restart();
    const uint64_t errors = d->statistics().errors;
    SubmitResult r;
    CHECK(decode(*d, inter[2], 3, &r).empty() && r == SubmitResult::Invalid);
    const std::vector<uint8_t> junk = {1, 2};
    CHECK(decode(*d, junk, 4, &r).empty() && r == SubmitResult::Invalid);
    CHECK(d->statistics().errors == errors + 2);
    // A key frame too large for the engine: refused, and the inter frames after it too, until a key frame that fits.
    Synth big;
    big.width = 4112;
    CHECK(decode(*d, synth(big), 5, &r).empty() && r == SubmitResult::Invalid);
    CHECK(decode(*d, inter[1], 6, &r).empty() && r == SubmitResult::Invalid);
    CHECK(!decode(*d, inter[0], 7, &r).empty() && r == SubmitResult::Accepted);
    // The other outputs: the same picture converted.
    for (PixelFormat format : {PixelFormat::Bgra8888, PixelFormat::Nv12, PixelFormat::P010}) {
      UniquePointer<IVideoDecoder> other = device.create_decoder(vp8_config(format));
      CHECK(other);
      if (!other) continue;
      model.restart();
      VideoFrame got;
      const std::vector<uint8_t> bytes = decode(*other, inter[0], 1, nullptr, &got);
      const std::vector<uint8_t> want = expected_i420(uint32_t(model.last_picture.load()), 80, 64);
      VideoFrameBuffer i420(b.arena), out(b.arena);
      CHECK(i420.allocate({80, 64, PixelFormat::I420}) && out.allocate({80, 64, format}));
      memcpy(i420.plane(0).data(), want.data(), 80 * 64);
      memcpy(i420.plane(1).data(), want.data() + 80 * 64, 40 * 32);
      memcpy(i420.plane(2).data(), want.data() + 80 * 64 + 40 * 32, 40 * 32);
      CHECK(convert_frame(i420.frame(), out));
      CHECK(bytes == frame_bytes(out.frame()) && got.limited_range == (format != PixelFormat::Bgra8888));
    }
    for (const std::string& problem : model.problems()) printf("  model: %s\n", problem.c_str());
    CHECK(model.problems().empty());
  }
  CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  CHECK(b.gpu.violations_copy().empty());
}

// A key frame that hangs (the wait gives up): no picture, the inter frames after it fail without reaching the engine; the next key
// frame decodes again.
void test_hang() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  const std::vector<std::vector<uint8_t>> frames = ivf_frames("vp8_inter.ivf");
  {
    UniquePointer<IVideoDecoder> d = device.create_decoder(vp8_config());
    CHECK(d);
    if (!d) return;
    model.hang = true;
    SubmitResult r;
    CHECK(decode(*d, frames[0], 1, &r).empty() && r == SubmitResult::Invalid);
    model.hang = false;
    const uint64_t runs = model.pictures.load();
    CHECK(decode(*d, frames[1], 2, &r).empty() && r == SubmitResult::Invalid && model.pictures.load() == runs);
    CHECK(as_vp8(d)->frames_failed() == 2 && d->statistics().errors == 2);
    model.restart();
    CHECK(!decode(*d, frames[0], 3, &r).empty() && r == SubmitResult::Accepted);
    CHECK(!decode(*d, frames[1], 4, &r).empty() && r == SubmitResult::Accepted && as_vp8(d)->frames_decoded() == 2);
  }
  CHECK(model.problems().empty());
}

// MFD_ERROR_STATUS not 0: counted, the picture kept.
void test_error_report() {
  Board b(0x22b0);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> d = device.create_decoder(vp8_config());
  CHECK(d);
  if (!d) return;
  const std::vector<std::vector<uint8_t>> frames = ivf_frames("vp8_intra.ivf");
  model.error_status = 0x20;
  const std::vector<uint8_t> got = decode(*d, frames[0], 1);
  CHECK(got == expected_i420(uint32_t(model.last_picture.load()), 64, 48));
  CHECK(as_vp8(d)->error_reports() == 1 && as_vp8(d)->last_error_status() == 0x20 && d->statistics().errors == 1);
  CHECK(model.problems().empty());
}

// Memory running out at the n-th allocation: the session is not made, or every frame either comes out right or is refused (and the
// frames that predict from a refused one too, until the next key frame); nothing is left allocated.
void test_out_of_memory() {
  Board b(0x1616);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  const std::vector<std::vector<uint8_t>> frames = ivf_frames("vp8_inter.ivf");
  const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
  bool completed = false;
  for (uint32_t n = 0; n < 300 && !completed; ++n) {
    model.restart();
    b.arena.fail_after(n);
    {
      UniquePointer<IVideoDecoder> d = device.create_decoder(vp8_config());
      if (d) {
        bool broken = false;
        for (int k = 0; k < 3; ++k) {
          SubmitResult r;
          const std::vector<uint8_t> got = decode(*d, frames[k], k, &r);
          if (r == SubmitResult::Accepted && !broken) {
            CHECK(got == expected_i420(uint32_t(model.last_picture.load()), 80, 64));
          } else {
            CHECK(r == SubmitResult::Invalid && got.empty());
            broken = true;   // the model's bookkeeping no longer follows the session's: later frames are only checked for refusal
          }
        }
        completed = as_vp8(d)->frames_decoded() == 3;
        if (completed) printf("  memory: all three frames on the engine from allocation %u on\n", n);
      }
    }
    b.arena.clear_failures();
    CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  }
  CHECK(completed);
  CHECK(b.gpu.violations_copy().empty());
}

// Suspended: frames fail (no engine); resumed: inter frames still fail (their references were not decoded) until a key frame.
// GT3: the second session on VCS1.
void test_suspend_and_second_engine() {
  {
    Board b(0x1616);
    CHECK(b.ok);
    if (!b.ok) return;
    MediaModel model(b.gpu);
    IntelGen8VideoDevice device(b.arena, *b.gt);
    CHECK(device.initialize());
    UniquePointer<IVideoDecoder> d = device.create_decoder(vp8_config());
    CHECK(d);
    if (!d) return;
    const std::vector<std::vector<uint8_t>> frames = ivf_frames("vp8_inter.ivf");
    CHECK(!decode(*d, frames[0], 1).empty());
    device.suspend();
    CHECK(b.gt->suspend() == MemStatus::Ok);
    SubmitResult r;
    CHECK(decode(*d, frames[1], 2, &r).empty() && r == SubmitResult::Invalid);
    CHECK(b.gt->resume() == MemStatus::Ok);
    device.resume();
    CHECK(decode(*d, frames[2], 3, &r).empty() && r == SubmitResult::Invalid);
    model.restart();
    CHECK(!decode(*d, frames[0], 4, &r).empty() && r == SubmitResult::Accepted && as_vp8(d)->frames_decoded() == 2);
    CHECK(model.problems().empty());
  }
  Board b(0x162b);
  CHECK(b.ok);
  if (!b.ok) return;
  MediaModel model(b.gpu);
  IntelGen8VideoDevice device(b.arena, *b.gt);
  CHECK(device.initialize());
  UniquePointer<IVideoDecoder> first = device.create_decoder(vp8_config()), second = device.create_decoder(vp8_config());
  CHECK(first && second);
  if (!first || !second) return;
  CHECK(as_vp8(first)->engine() == Gen8Engine::Vcs0 && as_vp8(second)->engine() == Gen8Engine::Vcs1);
  play(*second, model, "vp8_inter.ivf");
  CHECK(model.vcs1_pictures.load() == ivf_frames("vp8_inter.ivf").size());
  CHECK(model.problems().empty());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_parse_synthetic();
  test_parse_files();
  test_parse_damaged();
  test_device_and_files(0x1616);
  test_device_and_files(0x22b0);
  test_hang();
  test_error_report();
  test_out_of_memory();
  test_suspend_and_second_engine();
  if (g_failed) {
    printf("IntelGen8Vp8Test: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8Vp8Test: all passed\n");
  return 0;
}
