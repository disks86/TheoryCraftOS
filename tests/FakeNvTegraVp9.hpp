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

// Host tests only: a stand-in for the NVDEC firmware's VP9 decoder behind the host1x model (tests/FakeNvTegraHost1x.hpp, its engine_method hook),
// written from docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.4, the C5B0 method table and nvdec_vp9_pic_s, nvdec_vp9EntropyProbs_t,
// nvdec_vp9EntropyCounts_t and nvdec_status_s, with the offsets typed here by hand from those tables (it includes none of the unit's NVDEC headers).
//
// The reference is the CPU decoder's own Core driven step by step (through the Vp9Access friend it declares), so that what it knows in the middle of a
// frame is seen: the probabilities after the compressed header (what the engine must be given), the compressed header's results, the loop filter
// deltas, the symbol counts the frame produced, and the picture.
//
// On EXECUTE with AWAKEN (application VP9) it checks, against the next frame of the reference (in decoding order):
// - SET_CONTROL_PARAMS (codec 9, GPTIMER_ON, ERR_CONCEAL_ON) and that every buffer a method names lies inside a live DMA allocation of its size;
// - every field of nvdec_vp9_pic_s the reference knows, the "previous frame" flags from the model's own history, and zero where the unit puts zero
//   (encryption, the header skip, the surface format, the BSD control);
// - the probability table byte for byte (the reference's probabilities in the layout of section 5, as the status file states it);
// - the tile data (the frame behind its headers), its offsets and the tile size table;
// - the surfaces: 3 the frame's (chroma behind luma, rows to 64), 0-2 holding the reference's last, golden and alt-ref pictures with their sizes; the
//   segmentation map and motion vector buffers in pairs (read != write; this frame reads what the previous one wrote);
// then "decodes": the reference picture as pitch linear NV12 into surface 3, the reference's counts into the counter buffer, nvdec_status_s.
//
// This does not show that the real engine decodes: the setup it checks is what the document says the engine is given, completed by the choices the
// status file lists (E10c).
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/VideoCodec/Software/Vp9Core.hpp"

namespace drivertest {

// One frame of the reference, as the engine must be told of it.
struct Vp9RefFrame {
  std::vector<uint8_t> tiles;   // the frame behind its two headers
  bool key = false, intra_only = false, error_resilient = false, hp = false;
  int interp = 0, filter_level = 0, sharpness = 0, base_q = 0, y_dc = 0, uv_dc = 0, uv_ac = 0, log2_cols = 0, log2_rows = 0, refresh_flags = 0;
  int ref_slot[3] = {0, 0, 0}, sign_bias[3] = {0, 0, 0};
  bool shown = false;
  bool adapted = false, refreshed = false;   // the backward adaptation ran; the frame saved its context
  hardware::vp9::Segmentation seg;
  bool delta_enabled = false;
  int8_t ref_deltas[4] = {}, mode_deltas[2] = {};
  int tx_mode = 0, reference_mode = 0, comp_fixed_ref = 0, comp_var_ref[2] = {0, 0};
  std::vector<uint8_t> probs, counts;   // in the engine's layouts
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> plane[3];
  uint32_t plane_w[3] = {0, 0, 0}, plane_h[3] = {0, 0, 0};
};

// --- the engine's layouts, typed from Tegra.VideoEngines.md section 5

inline void vp9_put_probs(const hardware::vp9::FrameContext& fc, const hardware::vp9::Segmentation& seg, std::vector<uint8_t>* out) {
  using namespace hardware::vp9;
  std::vector<uint8_t>& s = *out;
  s.assign(3744, 0);
  for (int a = 0; a < 10; ++a)
    for (int l = 0; l < 10; ++l) {
      for (int k = 0; k < 8; ++k) s[0x000 + (a * 10 + l) * 8 + k] = vp9_kf_y_mode_prob[a][l][k];
      s[0x320 + a * 10 + l] = vp9_kf_y_mode_prob[a][l][8];
    }
  for (int k = 0; k < 7; ++k) s[0x387 + k] = seg.tree_probs[k];
  for (int k = 0; k < 3; ++k) s[0x38e + k] = seg.pred_probs[k];
  for (int m = 0; m < 10; ++m) {
    for (int k = 0; k < 8; ++k) s[0x3a0 + m * 8 + k] = vp9_kf_uv_mode_prob[m][k];
    s[0x3f0 + m] = vp9_kf_uv_mode_prob[m][8];
  }
  const int a = 0x400;
  for (int i = 0; i < 7; ++i)
    for (int k = 0; k < 3; ++k) s[a + 0x000 + i * 4 + k] = fc.inter_mode_probs[i][k];
  for (int i = 0; i < 4; ++i) s[a + 0x01c + i] = fc.intra_inter_prob[i];
  for (int m = 0; m < 10; ++m) {
    for (int k = 0; k < 8; ++k) s[a + 0x020 + m * 8 + k] = fc.uv_mode_prob[m][k];
    s[a + 0x120 + m] = fc.uv_mode_prob[m][8];
  }
  for (int i = 0; i < 2; ++i) {
    s[a + 0x070 + i] = fc.tx_probs.p8x8[i][0];
    for (int k = 0; k < 2; ++k) s[a + 0x072 + i * 2 + k] = fc.tx_probs.p16x16[i][k];
    for (int k = 0; k < 3; ++k) s[a + 0x076 + i * 3 + k] = fc.tx_probs.p32x32[i][k];
  }
  for (int g = 0; g < 4; ++g) {
    s[a + 0x07c + g] = fc.y_mode_prob[g][8];
    for (int k = 0; k < 8; ++k) s[a + 0x080 + g * 8 + k] = fc.y_mode_prob[g][k];
  }
  for (int i = 0; i < 16; ++i)
    for (int k = 0; k < 3; ++k) {
      s[a + 0x0a0 + i * 4 + k] = vp9_kf_partition_probs[i][k];
      s[a + 0x0a0 + 64 + i * 4 + k] = fc.partition_prob[i][k];
    }
  for (int i = 0; i < 4; ++i)
    for (int k = 0; k < 2; ++k) s[a + 0x12a + i * 2 + k] = fc.switchable_interp_prob[i][k];
  for (int i = 0; i < 5; ++i) s[a + 0x132 + i] = fc.comp_inter_prob[i];
  for (int i = 0; i < 3; ++i) s[a + 0x137 + i] = fc.skip_probs[i];
  const int mv = a + 0x13b;
  for (int k = 0; k < 3; ++k) s[mv + 0x00 + k] = fc.nmvc.joints[k];
  for (int c = 0; c < 2; ++c) {
    const NmvComponent& comp = fc.nmvc.comps[c];
    s[mv + 0x03 + c] = comp.sign;
    s[mv + 0x05 + c] = comp.class0[0];
    for (int k = 0; k < 3; ++k) s[mv + 0x07 + c * 3 + k] = comp.fp[k];
    s[mv + 0x0d + c] = comp.class0_hp;
    s[mv + 0x0f + c] = comp.hp;
    for (int k = 0; k < 10; ++k) s[mv + 0x11 + c * 10 + k] = comp.classes[k];
    for (int j = 0; j < 2; ++j)
      for (int k = 0; k < 3; ++k) s[mv + 0x25 + (c * 2 + j) * 3 + k] = comp.class0_fp[j][k];
    for (int k = 0; k < 10; ++k) s[mv + 0x31 + c * 10 + k] = comp.bits[k];
  }
  for (int i = 0; i < 5; ++i) {
    s[a + 0x180 + i * 2] = fc.single_ref_prob[i][0];
    s[a + 0x180 + i * 2 + 1] = fc.single_ref_prob[i][1];
    s[a + 0x18a + i] = fc.comp_ref_prob[i];
  }
  const int coef[4] = {0x1a0, 0x3e0, 0x620, 0x860};
  for (int t = 0; t < 4; ++t) {
    int at = a + coef[t];
    for (int i = 0; i < 2; ++i)
      for (int j = 0; j < 2; ++j)
        for (int k = 0; k < 6; ++k)
          for (int l = 0; l < 6; ++l, at += 4)
            for (int m = 0; m < 3; ++m) s[at + m] = fc.coef_probs[t][i][j][k][l][m];
  }
}

inline void vp9_put32(std::vector<uint8_t>& s, size_t at, unsigned v) {
  for (int i = 0; i < 4; ++i) s[at + i] = uint8_t(v >> (8 * i));
}

inline void vp9_put_counts(const hardware::vp9::FrameCounts& c, std::vector<uint8_t>* out) {
  using namespace hardware::vp9;
  std::vector<uint8_t>& s = *out;
  s.assign(13264, 0);
  // inter_mode_counts[7][3][2]: the branches of the inter-mode tree (ZERO | rest, NEAREST | rest, NEAR | NEW); the decoder's counts are per mode
  // (NEAREST 0, NEAR 1, ZERO 2, NEW 3).
  for (int i = 0; i < 7; ++i) {
    const unsigned* m = c.inter_mode[i];
    const unsigned node[3][2] = {{m[2], m[0] + m[1] + m[3]}, {m[0], m[1] + m[3]}, {m[1], m[3]}};
    for (int n = 0; n < 3; ++n)
      for (int b = 0; b < 2; ++b) vp9_put32(s, 0x000 + (i * 6 + n * 2 + b) * 4, node[n][b]);
  }
  auto rows = [&](size_t at, const unsigned* p, int n) {
    for (int i = 0; i < n; ++i) vp9_put32(s, at + i * 4, p[i]);
  };
  for (int i = 0; i < 4; ++i) rows(0x0a8 + i * 40, c.y_mode[i], 10);
  for (int i = 0; i < 10; ++i) rows(0x148 + i * 40, c.uv_mode[i], 10);
  for (int i = 0; i < 16; ++i) rows(0x2d8 + i * 16, c.partition[i], 4);
  for (int i = 0; i < 4; ++i) rows(0x3d8 + i * 12, c.switchable_interp[i], 3);
  for (int i = 0; i < 4; ++i) rows(0x408 + i * 8, c.intra_inter[i], 2);
  for (int i = 0; i < 5; ++i) rows(0x428 + i * 8, c.comp_inter[i], 2);
  for (int i = 0; i < 5; ++i) {
    rows(0x450 + (i * 2) * 8, c.single_ref[i][0], 2);
    rows(0x450 + (i * 2 + 1) * 8, c.single_ref[i][1], 2);
    rows(0x4a0 + i * 8, c.comp_ref[i], 2);
  }
  for (int i = 0; i < 2; ++i) {
    rows(0x4c8 + i * 16, c.tx.p32x32[i], 4);
    rows(0x4e8 + i * 12, c.tx.p16x16[i], 3);
    rows(0x500 + i * 8, c.tx.p8x8[i], 2);
  }
  for (int i = 0; i < 3; ++i) rows(0x510 + i * 8, c.skip[i], 2);
  const size_t mv = 0x528;
  rows(mv + 0x000, c.mv_joints, 4);
  for (int k = 0; k < 2; ++k) {
    const NmvComponentCounts& m = c.mv_comps[k];
    rows(mv + 0x010 + k * 8, m.sign, 2);
    rows(mv + 0x020 + k * 44, m.classes, 11);
    rows(mv + 0x078 + k * 8, m.class0, 2);
    for (int j = 0; j < 10; ++j) rows(mv + 0x088 + (k * 10 + j) * 8, m.bits[j], 2);
    for (int j = 0; j < 2; ++j) rows(mv + 0x128 + (k * 2 + j) * 16, m.class0_fp[j], 4);
    rows(mv + 0x168 + k * 16, m.fp, 4);
    rows(mv + 0x188 + k * 8, m.class0_hp, 2);
    rows(mv + 0x198 + k * 8, m.hp, 2);
  }
  const size_t coef[4] = {0x6d0, 0xfd0, 0x18d0, 0x21d0};
  size_t eob = 0x2ad0;
  for (int t = 0; t < 4; ++t) {
    size_t at = coef[t];
    for (int i = 0; i < 2; ++i)
      for (int j = 0; j < 2; ++j)
        for (int k = 0; k < 6; ++k) {
          for (int l = 0; l < 6; ++l, at += 16) rows(at, c.coef[t][i][j][k][l], 4);
          rows(eob, c.eob_branch[t][i][j][k], 6);
          eob += 24;
        }
  }
}

}  // namespace drivertest

namespace hardware::vp9 {

// The test's access to the Core (the friend it declares): its decode_frame() step by step, with what the engine must be given captured at the point
// where it is known. The steps are those of Core::decode_frame() (Vp9Syntax.cpp) for a decoder without an offload or external references.
struct Vp9Access {
  static bool decode(Core& c, ConstByteView data, std::vector<drivertest::Vp9RefFrame>* frames) {
    int shown = -1;
    FrameHeaderInfo info;
    c.new_fb_idx_ = -1;
    auto fail = [&]() {
      if (c.new_fb_idx_ >= 0) c.frames_[c.new_fb_idx_].ref_count = 0;
      c.new_fb_idx_ = -1;
      c.need_resync_ = true;
      return false;
    };
    BitReader rb(data);
    uint32_t header_size = 0;
    if (!c.read_uncompressed_header(rb, &header_size, &shown, &info)) return fail();
    if (info.show_existing_frame) return true;
    if (header_size == 0) return fail();
    const uint64_t offset = rb.bytes_read();
    if (offset > data.size() || header_size > data.size() - offset) return fail();
    c.use_prev_frame_mvs_ = !c.error_resilient_ && c.width_ == c.last_width_ && c.height_ == c.last_height_ && !c.last_intra_only_ && c.last_show_frame_ &&
                            c.last_frame_type_ != 0 && c.prev_frame_idx_ >= 0 && c.frames_[c.prev_frame_idx_].mi_cols == c.mi_cols_ &&
                            c.frames_[c.prev_frame_idx_].mi_rows == c.mi_rows_;
    c.fc_ = c.frame_contexts_[c.frame_context_idx_];
    if (!c.fc_.initialized) return fail();
    c.corrupted_ = false;
    if (!c.read_compressed_header(data.subview(offset, header_size))) return fail();
    drivertest::Vp9RefFrame r;
    drivertest::vp9_put_probs(c.fc_, c.seg_, &r.probs);
    r.tx_mode = c.tx_mode_;
    r.reference_mode = c.reference_mode_;
    r.comp_fixed_ref = c.comp_fixed_ref_;
    r.comp_var_ref[0] = c.comp_var_ref_[0];
    r.comp_var_ref[1] = c.comp_var_ref_[1];
    r.delta_enabled = c.lf_.mode_ref_delta_enabled;
    for (int i = 0; i < 4; ++i) r.ref_deltas[i] = c.lf_.ref_deltas[i];
    for (int i = 0; i < 2; ++i) r.mode_deltas[i] = c.lf_.mode_deltas[i];
    c.count_enabled_ = !c.frame_parallel_decoding_mode_;
    __builtin_memset(&c.counts_, 0, sizeof c.counts_);
    for (ModeInfo& m : c.mi_) m = ModeInfo();
    for (int32_t& g : c.grid_) g = 0;
    if (c.lf_.filter_level) c.loop_filter_frame_init();
    c.cur_frame_ = &c.frames_[c.new_fb_idx_];
    if (!c.decode_tiles(data.subview(offset + header_size, data.size() - offset - header_size))) return fail();
    drivertest::vp9_put_counts(c.counts_, &r.counts);
    if (!c.error_resilient_ && !c.frame_parallel_decoding_mode_) {
      c.adapt_coef_probs();
      if (!(c.frame_type_ == 0 || c.intra_only_)) {
        c.adapt_mode_probs();
        c.adapt_mv_probs();
      }
    }
    r.adapted = !c.error_resilient_ && !c.frame_parallel_decoding_mode_;
    r.refreshed = c.refresh_frame_context_;
    if (c.refresh_frame_context_) c.frame_contexts_[c.frame_context_idx_] = c.fc_;
    if (c.lf_.filter_level) c.loop_filter_frame();
    OffloadFrame o;
    c.fill_offload_frame(&o, data, static_cast<uint32_t>(offset), header_size, false);
    const uint64_t headers = offset + header_size;
    r.tiles.assign(data.data() + headers, data.data() + data.size());
    r.key = o.info.key_frame;
    r.intra_only = !o.info.key_frame && o.info.intra_only;
    r.shown = o.info.show_frame;
    r.error_resilient = o.error_resilient;
    r.hp = o.hp_mv;
    r.interp = o.interp_filter;
    r.filter_level = o.filter_level;
    r.sharpness = o.sharpness_level;
    r.base_q = o.base_qindex;
    r.y_dc = o.y_dc_delta_q;
    r.uv_dc = o.uv_dc_delta_q;
    r.uv_ac = o.uv_ac_delta_q;
    r.log2_cols = o.log2_tile_cols;
    r.log2_rows = o.log2_tile_rows;
    r.refresh_flags = o.refresh_frame_flags;
    for (int i = 0; i < 3; ++i) {
      r.ref_slot[i] = o.ref_slot[i];
      r.sign_bias[i] = o.sign_bias[i];
    }
    r.seg = o.seg;
    r.width = uint32_t(o.info.width);
    r.height = uint32_t(o.info.height);
    for (int p = 0; p < 3; ++p) {
      r.plane_w[p] = uint32_t(o.plane_width[p]);
      r.plane_h[p] = uint32_t(o.plane_height[p]);
      for (uint32_t y = 0; y < r.plane_h[p]; ++y)
        for (uint32_t x = 0; x < r.plane_w[p]; ++x) r.plane[p].push_back(uint8_t(o.plane[p][uint64_t(y) * o.stride[p] + x]));
    }
    frames->push_back(std::move(r));
    c.install_frame();
    return true;
  }
};

}  // namespace hardware::vp9

namespace drivertest {

// The reference frames of a stream of packets (superframes split as Vp9Decoder splits them).
inline void vp9_reference_frames(allocators::IAllocator& allocator, const std::vector<std::vector<uint8_t>>& packets, std::vector<Vp9RefFrame>* out) {
  std::unique_ptr<hardware::vp9::Core> core(new hardware::vp9::Core(allocator));
  for (const std::vector<uint8_t>& p : packets) {
    if (p.empty()) continue;
    std::vector<std::pair<size_t, size_t>> frames;   // (offset, size)
    const uint8_t marker = p.back();
    bool super = false;
    if ((marker & 0xe0) == 0xc0) {
      const size_t count = (marker & 7) + 1, mag = ((marker >> 3) & 3) + 1, index = 2 + mag * count;
      if (p.size() >= index && p[p.size() - index] == marker) {
        size_t pos = p.size() - index + 1, at = 0;
        for (size_t i = 0; i < count; ++i) {
          size_t size = 0;
          for (size_t b = 0; b < mag; ++b) size |= size_t(p[pos++]) << (8 * b);
          if (size > p.size() - index - at) break;
          frames.emplace_back(at, size);
          at += size;
        }
        super = true;
      }
    }
    if (!super) frames.emplace_back(0, p.size());
    for (const auto& f : frames) (void)hardware::vp9::Vp9Access::decode(*core, ConstByteView(p.data() + f.first, f.second), out);
  }
}

class FakeNvTegraVp9 {
 public:
  static constexpr uint32_t kClass = 0xF0;
  // Offsets from Tegra.VideoEngines.md section 3 (class C5B0), typed by hand.
  static constexpr uint32_t kApplicationId = 0x200, kExecute = 0x300, kControlParams = 0x400, kSetup = 0x404, kInBuf = 0x408, kPictureIndex = 0x40c,
                            kSliceOffsets = 0x410, kStatus = 0x424, kLuma0 = 0x430, kChroma0 = 0x474, kProbs = 0x5c0, kCounts = 0x5c4,
                            kSegRead = 0x5c8, kSegWrite = 0x5cc, kTileSizes = 0x5d0, kMvWrite = 0x5d4, kMvRead = 0x5d8, kFilter = 0x5dc;

  FakeNvTegraVp9(FakeNvTegraHost1x& host1x, DmaArena& arena) : arena_(arena) {
    host1x.engine_method = [this](uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) { method(ch, cls, offset, value); };
  }

  const std::vector<Vp9RefFrame>* reference = nullptr;
  uint32_t error_status = 0;   // written into error_status (and mbs_in_error = 1) of every frame
  bool skip_checks = false;    // decode without comparing (a stream the reference cannot predict)

  std::vector<std::string> violations;
  uint32_t executes = 0;
  std::vector<uint32_t> picture_indices;

 private:
  struct Channel {
    uint32_t pending = ~0u;
    std::map<uint32_t, uint32_t> methods;
    uint32_t next = 0;
    std::map<uint64_t, int> holds;     // surface address -> the frame last written there
    int slots[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    bool has_last = false, last_key = false, last_show = false;
    uint32_t last_w = 0, last_h = 0;
    uint64_t last_mv_write = 0, last_seg_write = 0;
    uint32_t seg_w = 0, seg_h = 0;     // the frame size of last_seg_write
  };

  void violation(uint32_t ch, const std::string& what) { violations.push_back("ch" + std::to_string(ch) + " frame " + std::to_string(channels_[ch].next) + ": " + what); }

  uint64_t address(uint32_t ch, uint32_t method) {
    Channel& c = channels_[ch];
    auto it = c.methods.find(method);
    return it == c.methods.end() ? 0 : uint64_t{it->second} << 8;
  }
  uint8_t* buffer(uint32_t ch, uint32_t method, uint64_t bytes, const char* what) {
    Channel& c = channels_[ch];
    if (!c.methods.count(method)) {
      violation(ch, std::string("no ") + what);
      return nullptr;
    }
    const uint64_t a = address(ch, method);
    if (!arena_.device_range_ok(a, bytes)) {
      violation(ch, std::string(what) + " outside device memory");
      return nullptr;
    }
    return reinterpret_cast<uint8_t*>(a);
  }
  static uint32_t le(const uint8_t* p, uint32_t offset, uint32_t bytes) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < bytes; ++i) v |= uint32_t(p[offset + i]) << (8 * i);
    return v;
  }

  void method(uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) {
    if (cls != kClass) return;
    Channel& c = channels_[ch];
    if (offset == 0x10) {
      c.pending = value << 2;
    } else if (offset == 0x11) {
      if (c.pending == ~0u) {
        violation(ch, "METHOD_DATA without METHOD_OFFSET");
        return;
      }
      c.methods[c.pending] = value;
      if (c.pending == kExecute) {
        if (!(value & (1u << 8))) violation(ch, "EXECUTE without AWAKEN");
        execute(ch);
        c.methods.clear();
      }
    }
  }

  void expect(uint32_t ch, const char* name, int64_t got, int64_t want) {
    if (got != want) violation(ch, std::string(name) + " " + std::to_string(got) + " not " + std::to_string(want));
  }

  void execute(uint32_t ch) {
    Channel& c = channels_[ch];
    ++executes;
    picture_indices.push_back(c.methods.count(kPictureIndex) ? c.methods[kPictureIndex] : ~0u);
    if (c.methods[kApplicationId] != 9) violation(ch, "SET_APPLICATION_ID not VP9");
    const uint32_t control = c.methods[kControlParams];
    if ((control & 0xF) != 9 || !(control & (1u << 4)) || !(control & (1u << 6))) violation(ch, "SET_CONTROL_PARAMS " + std::to_string(control));
    const uint8_t* s = buffer(ch, kSetup, 256, "picture setup");
    if (!s) return;
    const Vp9RefFrame* r = nullptr;
    if (!skip_checks) {
      if (!reference || c.next >= reference->size()) {
        violation(ch, "more frames than the reference decoder made");
        return;
      }
      r = &(*reference)[c.next];
    }
    const uint32_t width = le(s, 0x60, 2), height = le(s, 0x62, 2), pitch = le(s, 0x64, 2);
    const uint32_t rows = (height + 63) / 64 * 64;
    if (width == 0 || height == 0 || width > 4096 || height > 4096 || pitch % 256 != 0 || pitch < (width + 63) / 64 * 64 || le(s, 0x66, 2) != pitch) {
      violation(ch, "frame size or stride");
      return;
    }
    if (r) check_setup(ch, s, *r);
    const bool key = s[0x68] & 1, intra_only = (s[0x68] >> 5) & 1;
    // The probabilities, the counters, the tiles.
    const uint8_t* probs = buffer(ch, kProbs, 3744, "probability table");
    uint8_t* counts = buffer(ch, kCounts, 13264, "counter buffer");
    const uint32_t stream_len = le(s, 0x30, 4);
    const uint8_t* data = buffer(ch, kInBuf, stream_len, "tile data");
    const uint8_t* offsets = buffer(ch, kSliceOffsets, 8, "slice offsets");
    const uint8_t* tile_sizes = buffer(ch, kTileSizes, 256 * 8, "tile sizes");
    const uint64_t blocks = uint64_t((width + 63) / 64) * 8 * ((height + 63) / 64) * 8;
    const uint8_t* seg_read = buffer(ch, kSegRead, blocks, "segment read buffer");
    const uint8_t* seg_write = buffer(ch, kSegWrite, blocks, "segment write buffer");
    const uint8_t* mv_read = buffer(ch, kMvRead, blocks * 16, "motion vector read buffer");
    const uint8_t* mv_write = buffer(ch, kMvWrite, blocks * 16, "motion vector write buffer");
    const uint8_t* filter = buffer(ch, kFilter, uint64_t((width + 63) / 64) * 32 * 1024, "filter buffer");
    if (!probs || !counts || !data || !offsets || !tile_sizes || !seg_read || !seg_write || !mv_read || !mv_write || !filter) return;
    if (seg_read == seg_write || mv_read == mv_write) violation(ch, "read and write buffers are the same");
    const bool same_size = c.has_last && c.last_w == width && c.last_h == height;
    if (same_size && c.last_mv_write != 0 && address(ch, kMvRead) != c.last_mv_write) violation(ch, "motion vectors not the previous frame's");
    if (c.last_seg_write != 0 && c.seg_w == width && c.seg_h == height && address(ch, kSegRead) != c.last_seg_write)
      violation(ch, "segmentation map not the previous frame's");
    if (r) {
      if (memcmp(probs, r->probs.data(), 3744) != 0) {
        uint32_t at = 0;
        while (at < 3744 && probs[at] == r->probs[at]) ++at;
        violation(ch, "probability table differs from byte " + std::to_string(at) + ": " + std::to_string(probs[at]) + " not " + std::to_string(r->probs[at]));
      }
      if (stream_len != r->tiles.size() || memcmp(data, r->tiles.data(), r->tiles.size()) != 0) violation(ch, "tile data not the frame's");
      if (le(offsets, 0, 4) != 0 || le(offsets, 4, 4) != stream_len) violation(ch, "slice offsets");
      check_tiles(ch, tile_sizes, *r);
    }
    // Surfaces: 3 the frame's, 0-2 the references.
    uint64_t luma[4], chroma[4];
    for (uint32_t i = 0; i < 4; ++i) {
      if (!c.methods.count(kLuma0 + 4 * i) || !c.methods.count(kChroma0 + 4 * i)) {
        violation(ch, "surface " + std::to_string(i) + " not given");
        return;
      }
      luma[i] = address(ch, kLuma0 + 4 * i);
      chroma[i] = address(ch, kChroma0 + 4 * i);
      const uint32_t p = i == 3 ? pitch : le(s, 0x4c + 8 * i, 2), h = i == 3 ? height : le(s, 0x4a + 8 * i, 2);
      const uint64_t bytes = uint64_t{p} * ((h + 63) / 64 * 64);
      if (chroma[i] != luma[i] + bytes) violation(ch, "chroma of surface " + std::to_string(i) + " not behind its luma");
      if (!arena_.device_range_ok(luma[i], bytes + bytes / 2)) {
        violation(ch, "surface " + std::to_string(i) + " outside device memory");
        return;
      }
    }
    if (r && !key && !intra_only) {
      for (uint32_t i = 0; i < 3; ++i) {
        const int want = c.slots[r->ref_slot[i]];
        auto it = c.holds.find(luma[i]);
        const int held = it == c.holds.end() ? -2 : it->second;
        if (want >= 0 && held != want) violation(ch, "surface " + std::to_string(i) + " does not hold the reference");
        if (want >= 0) {
          expect(ch, "ref width", le(s, 0x48 + 8 * i, 2), (*reference)[size_t(want)].width);
          expect(ch, "ref height", le(s, 0x4a + 8 * i, 2), (*reference)[size_t(want)].height);
        }
      }
    }
    // "Decode".
    uint8_t* out = reinterpret_cast<uint8_t*>(luma[3]);
    const uint64_t luma_bytes = uint64_t{pitch} * rows;
    if (r) {
      for (uint32_t y = 0; y < r->plane_h[0]; ++y) memcpy(out + uint64_t{y} * pitch, r->plane[0].data() + uint64_t{y} * r->plane_w[0], r->plane_w[0]);
      for (uint32_t y = 0; y < r->plane_h[1]; ++y)
        for (uint32_t x = 0; x < r->plane_w[1]; ++x) {
          out[luma_bytes + uint64_t{y} * pitch + 2 * x] = r->plane[1][uint64_t{y} * r->plane_w[1] + x];
          out[luma_bytes + uint64_t{y} * pitch + 2 * x + 1] = r->plane[2][uint64_t{y} * r->plane_w[2] + x];
        }
      memcpy(counts, r->counts.data(), 13264);
    }
    c.holds[luma[3]] = int(c.next);
    const uint32_t refresh = r ? uint32_t(r->refresh_flags) : 0;
    for (int i = 0; i < 8; ++i)
      if ((refresh >> i) & 1) c.slots[i] = int(c.next);
    c.has_last = true;
    c.last_key = key;
    c.last_show = r ? r->shown : false;
    c.last_w = width;
    c.last_h = height;
    c.last_mv_write = address(ch, kMvWrite);
    if (s[0x80]) {
      c.last_seg_write = address(ch, kSegWrite);
      c.seg_w = width;
      c.seg_h = height;
    }
    uint8_t* status = buffer(ch, kStatus, 56, "status");
    if (status) {
      const uint32_t mbs = ((width + 15) / 16) * ((height + 15) / 16);
      const uint32_t words[4] = {error_status ? mbs - 1 : mbs, error_status ? 1u : 0u, 1000, error_status};
      memcpy(status, words, sizeof(words));
    }
    ++c.next;
  }

  void check_tiles(uint32_t ch, const uint8_t* table, const Vp9RefFrame& r) {
    const uint32_t tiles = (1u << r.log2_cols) << r.log2_rows;
    uint64_t at = 0;
    for (uint32_t t = 0; t < tiles; ++t) {
      uint64_t size = r.tiles.size() - at;
      if (t + 1 < tiles) {
        size = uint64_t{r.tiles[at]} << 24 | uint64_t{r.tiles[at + 1]} << 16 | uint64_t{r.tiles[at + 2]} << 8 | r.tiles[at + 3];
        at += 4;
      }
      if (le(table, t * 8, 4) != at || le(table, t * 8 + 4, 4) != size) violation(ch, "tile " + std::to_string(t) + " size entry");
      at += size;
    }
  }

  void check_setup(uint32_t ch, const uint8_t* s, const Vp9RefFrame& r) {
    Channel& c = channels_[ch];
    for (uint32_t o = 0; o < 0x30; ++o)
      if (s[o]) {
        violation(ch, "encryption parameters not zero");
        break;
      }
    expect(ch, "enable_encryption", le(s, 0x34, 4), 0);
    expect(ch, "sw_hdr_skip_length/key slot/ssm", le(s, 0x38, 4), 0);
    expect(ch, "tileformat/gob_height", s[0x40], 0);
    expect(ch, "Vp9BsdCtrlOffset", le(s, 0x44, 4), 0);
    expect(ch, "width", le(s, 0x60, 2), r.width);
    expect(ch, "height", le(s, 0x62, 2), r.height);
    const uint8_t flags = s[0x68];
    expect(ch, "keyFrame", flags & 1, r.key);
    expect(ch, "prevIsKeyFrame", (flags >> 1) & 1, c.has_last && c.last_key);
    expect(ch, "resolutionChange", (flags >> 2) & 1, c.has_last && (c.last_w != r.width || c.last_h != r.height));
    expect(ch, "errorResilient", (flags >> 3) & 1, r.error_resilient);
    expect(ch, "prevShowFrame", (flags >> 4) & 1, c.has_last && c.last_show);
    expect(ch, "intraOnly", (flags >> 5) & 1, r.intra_only);
    expect(ch, "refFrameSignBias[0]", s[0x6c], 0);
    for (int i = 0; i < 3; ++i) expect(ch, "refFrameSignBias", s[0x6d + i], r.sign_bias[i] != 0);
    expect(ch, "loopFilterLevel", s[0x70], r.filter_level);
    expect(ch, "loopFilterSharpness", s[0x71], r.sharpness);
    expect(ch, "qpYAc", s[0x72], r.base_q);
    expect(ch, "qpYDc", int8_t(s[0x73]), r.y_dc);
    expect(ch, "qpChAc", int8_t(s[0x74]), r.uv_ac);
    expect(ch, "qpChDc", int8_t(s[0x75]), r.uv_dc);
    expect(ch, "lossless", s[0x76], r.base_q == 0 && r.y_dc == 0 && r.uv_dc == 0 && r.uv_ac == 0);
    expect(ch, "transform_mode", s[0x77], r.tx_mode);
    expect(ch, "allow_high_precision_mv", s[0x78], r.hp);
    expect(ch, "mcomp_filter_type", s[0x79], r.interp);
    expect(ch, "comp_pred_mode", s[0x7a], r.reference_mode);
    if (r.reference_mode != 0) {   // (the references of compound prediction mean nothing without it; the CPU decoder keeps stale ones)
      expect(ch, "comp_fixed_ref", s[0x7b], r.comp_fixed_ref);
      expect(ch, "comp_var_ref[0]", s[0x7c], r.comp_var_ref[0]);
      expect(ch, "comp_var_ref[1]", s[0x7d], r.comp_var_ref[1]);
    } else if (s[0x7b] != 0 || s[0x7c] != 0 || s[0x7d] != 0) {
      violation(ch, "compound references without compound prediction");
    }
    expect(ch, "log2_tile_columns", s[0x7e], r.log2_cols);
    expect(ch, "log2_tile_rows", s[0x7f], r.log2_rows);
    expect(ch, "segmentEnabled", s[0x80], r.seg.enabled);
    if (r.seg.enabled) {
      expect(ch, "segmentMapUpdate", s[0x81], r.seg.update_map);
      expect(ch, "segmentMapTemporalUpdate", s[0x82], r.seg.temporal_update);
      expect(ch, "segmentFeatureMode", s[0x83], r.seg.abs_delta);
      for (int i = 0; i < 8; ++i)
        for (int f = 0; f < 4; ++f) {
          expect(ch, "segmentFeatureEnable", s[0x84 + i * 4 + f], (r.seg.feature_mask[i] >> f) & 1);
          expect(ch, "segmentFeatureData", int16_t(le(s, 0xa4 + (i * 4 + f) * 2, 2)), r.seg.feature_data[i][f]);
        }
    }
    expect(ch, "modeRefLfEnabled", s[0xe4], r.delta_enabled);
    for (int i = 0; i < 4; ++i) expect(ch, "mbRefLfDelta", int8_t(s[0xe5 + i]), r.ref_deltas[i]);
    for (int i = 0; i < 2; ++i) expect(ch, "mbModeLfDelta", int8_t(s[0xe9 + i]), r.mode_deltas[i]);
    const uint32_t sb_cols = (r.width + 63) / 64;
    expect(ch, "Vp9FltAboveOffset", le(s, 0xec, 4), sb_cols * 16 * 1024);
    expect(ch, "v1 bit_depth", (s[0xf0] >> 1) & 0xF, 8);
    expect(ch, "v1 external_ref_mem_dis", s[0xf0] & 1, 0);
  }

  DmaArena& arena_;
  std::map<uint32_t, Channel> channels_;
};

}  // namespace drivertest
