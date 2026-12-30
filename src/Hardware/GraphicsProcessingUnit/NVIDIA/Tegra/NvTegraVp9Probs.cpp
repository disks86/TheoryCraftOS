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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVp9Probs.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideoTables.hpp"

namespace hardware::nv_tegra {

using namespace vp9;

namespace {

// --- the uncompressed header (VP9 6.2)

bool read_color_config(BitReader& rb, int profile) {
  if (profile >= 2) (void)rb.bit();   // ten_or_twelve_bit
  const int color_space = rb.literal(3);
  if (color_space != 7) {             // not CS_RGB
    (void)rb.bit();                   // color_range
    if (profile == 1 || profile == 3) {
      (void)rb.literal(2);            // subsampling_x, subsampling_y
      if (rb.bit() != 0) [[unlikely]] return false;   // reserved_zero
    }
  } else if (profile == 1 || profile == 3) {
    if (rb.bit() != 0) [[unlikely]] return false;
  } else [[unlikely]] {
    return false;                     // RGB needs 4:4:4, which profiles 0 and 2 do not have
  }
  return true;
}

void skip_frame_size(BitReader& rb) {
  (void)rb.literal(16);
  (void)rb.literal(16);
}
void skip_render_size(BitReader& rb) {
  if (rb.bit()) skip_frame_size(rb);
}
bool sync_code(BitReader& rb) { return rb.literal(8) == 0x49 && rb.literal(8) == 0x83 && rb.literal(8) == 0x42; }

// --- probabilities (VP9 8.4.2)

uint8_t get_prob(unsigned num, unsigned den) {
  const uint64_t p = (uint64_t{num} * 256 + (den >> 1)) / den;
  return static_cast<uint8_t>(p > 255 ? 255 : p < 1 ? 1 : p);
}
uint8_t weighted_prob(int prob1, int prob2, int factor) { return static_cast<uint8_t>((prob1 * (256 - factor) + prob2 * factor + 128) >> 8); }
uint8_t merge_probs(uint8_t pre_prob, const unsigned ct[2], unsigned count_sat, unsigned max_update_factor) {
  const unsigned den = ct[0] + ct[1];
  const uint8_t prob = den == 0 ? 128 : get_prob(ct[0], den);
  const unsigned count = den < count_sat ? den : count_sat;
  const unsigned factor = max_update_factor * count / count_sat;
  return weighted_prob(pre_prob, prob, static_cast<int>(factor));
}
uint8_t mode_mv_merge_probs(uint8_t pre_prob, const unsigned ct[2]) {
  const unsigned den = ct[0] + ct[1];
  if (den == 0) return pre_prob;
  const unsigned count = den < static_cast<unsigned>(MODE_MV_COUNT_SAT) ? den : static_cast<unsigned>(MODE_MV_COUNT_SAT);
  return weighted_prob(pre_prob, get_prob(ct[0], den), count_to_update_factor[count]);
}
// The tree's node probabilities merged with the counts of its leaves; the count of the subtree at `node`. (Trees have at most 10 leaves, so the
// recursion is at most 9 deep.)
unsigned tree_merge(int node, const int8_t* tree, const uint8_t* pre, const unsigned* counts, uint8_t* probs) {
  const int l = tree[node], r = tree[node + 1];
  const unsigned left = l <= 0 ? counts[-l] : tree_merge(l, tree, pre, counts, probs);
  const unsigned right = r <= 0 ? counts[-r] : tree_merge(r, tree, pre, counts, probs);
  const unsigned ct[2] = {left, right};
  probs[node >> 1] = mode_mv_merge_probs(pre[node >> 1], ct);
  return left + right;
}

int inv_recenter_nonneg(int v, int m) {
  if (v > 2 * m) return v;
  return (v & 1) ? m - ((v + 1) >> 1) : m + (v >> 1);
}
int inv_remap_prob(int v, int m) {
  v = inv_map_table[v];
  --m;
  if ((m << 1) <= MAX_PROB) return 1 + inv_recenter_nonneg(v, m);
  return MAX_PROB - inv_recenter_nonneg(v, MAX_PROB - 1 - m);
}
int decode_term_subexp(BoolDecoder& r) {
  if (!r.bit()) return r.literal(4);
  if (!r.bit()) return r.literal(4) + 16;
  if (!r.bit()) return r.literal(5) + 32;
  const int v = r.literal(7);
  return (v < 65 ? v : (v << 1) - 65 + r.bit()) + 64;
}

class Updater {
 public:
  explicit Updater(BoolDecoder& r) : r_(r) {}
  void diff(uint8_t* p) {
    if (!r_.read(252)) return;
    const int delta = decode_term_subexp(r_);
    if (delta >= 254) [[unlikely]] {
      bad_ = true;
      return;
    }
    *p = static_cast<uint8_t>(inv_remap_prob(delta, *p));
  }
  // The motion vector probabilities: a 7-bit value (VP9 6.3.17 update_mv_prob).
  void mv(uint8_t* p) {
    if (r_.read(252)) *p = static_cast<uint8_t>((r_.literal(7) << 1) | 1);
  }
  bool bad() const { return bad_; }

 private:
  BoolDecoder& r_;
  bool bad_ = false;
};

int band_contexts(int band) { return band == 0 ? 3 : 6; }

// --- the engine's layouts

namespace P = nvdec_layout::nvdec_vp9EntropyProbs_t;
namespace A = nvdec_layout::nvdec_vp9AdaptiveEntropyProbs_t;
namespace N = nvdec_layout::nvdec_nmv_context;
namespace C = nvdec_layout::nvdec_vp9EntropyCounts_t;
namespace NC = nvdec_layout::nvdec_nmv_context_counts;

// Byte writes into the structure (the caller checked its size once; each write is bounds-checked again by the view).
class Writer {
 public:
  explicit Writer(ByteView s) : s_(s) {}
  void put(uint32_t at, uint8_t value) { s_[at] = value; }
  // `n` probabilities into an array of rows of `stride` (the engine pads short rows).
  void row(uint32_t at, const uint8_t* p, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) s_[at + i] = p[i];
  }

 private:
  ByteView s_;
};

class Reader {
 public:
  explicit Reader(ConstByteView s) : s_(s) {}
  unsigned u32(uint32_t at) const {
    return static_cast<unsigned>(s_[at]) | static_cast<unsigned>(s_[at + 1]) << 8 | static_cast<unsigned>(s_[at + 2]) << 16 |
           static_cast<unsigned>(s_[at + 3]) << 24;
  }
  // `n` consecutive counters from `at` on.
  void row(uint32_t at, unsigned* out, uint32_t n) const {
    for (uint32_t i = 0; i < n; ++i) out[i] = u32(at + 4 * i);
  }

 private:
  ConstByteView s_;
};

}  // namespace

bool nv_vp9_parse_header(ConstByteView frame, NvTegraVp9Header* out) {
  NvTegraVp9Header h;
  BitReader rb(frame);
  if (rb.literal(2) != 2) [[unlikely]] return false;   // frame_marker
  int profile = rb.bit();
  profile |= rb.bit() << 1;
  if (profile == 3 && rb.bit() != 0) [[unlikely]] return false;   // reserved_zero
  h.show_existing_frame = rb.bit() != 0;
  if (h.show_existing_frame) {
    (void)rb.literal(3);
    if (rb.error()) [[unlikely]] return false;
    *out = h;
    return true;
  }
  const bool key = rb.bit() == 0;
  const bool show_frame = rb.bit() != 0;
  h.error_resilient = rb.bit() != 0;
  if (key) {
    if (!sync_code(rb) || !read_color_config(rb, profile)) [[unlikely]] return false;
    skip_frame_size(rb);
    skip_render_size(rb);
    h.intra = true;
  } else {
    const bool intra_only = show_frame ? false : rb.bit() != 0;
    h.reset_frame_context = h.error_resilient ? 0 : rb.literal(2);
    if (intra_only) {
      if (!sync_code(rb)) [[unlikely]] return false;
      if (profile > 0 && !read_color_config(rb, profile)) [[unlikely]] return false;
      (void)rb.literal(8);   // refresh_frame_flags
      skip_frame_size(rb);
      skip_render_size(rb);
      h.intra = true;
    } else {
      (void)rb.literal(8);
      for (int i = 0; i < 3; ++i) (void)rb.literal(4);   // ref_frame_idx, sign_bias
      bool found = false;
      for (int i = 0; i < 3 && !found; ++i) found = rb.bit() != 0;
      if (!found) skip_frame_size(rb);
      skip_render_size(rb);
      (void)rb.bit();                    // allow_high_precision_mv
      if (!rb.bit()) (void)rb.literal(2);   // is_filter_switchable, raw_interpolation_filter
    }
  }
  if (!h.error_resilient) (void)rb.literal(2);   // refresh_frame_context, frame_parallel_decoding_mode
  h.frame_context_idx = rb.literal(2);
  h.filter_level = rb.literal(6);
  h.sharpness_level = rb.literal(3);
  h.mode_ref_delta_enabled = rb.bit() != 0;
  if (h.mode_ref_delta_enabled) {
    h.mode_ref_delta_update = rb.bit() != 0;
    if (h.mode_ref_delta_update) {
      for (int i = 0; i < MAX_REF_FRAMES; ++i) {
        h.ref_delta_present[i] = rb.bit() != 0;
        if (h.ref_delta_present[i]) h.ref_delta[i] = static_cast<int8_t>(rb.signed_literal(6));
      }
      for (int i = 0; i < 2; ++i) {
        h.mode_delta_present[i] = rb.bit() != 0;
        if (h.mode_delta_present[i]) h.mode_delta[i] = static_cast<int8_t>(rb.signed_literal(6));
      }
    }
  }
  if (rb.error()) [[unlikely]] return false;
  *out = h;
  return true;
}

void NvTegraVp9LoopFilterDeltas::apply(const NvTegraVp9Header& header) {
  if (!header.mode_ref_delta_update) return;
  for (int i = 0; i < MAX_REF_FRAMES; ++i) {
    if (header.ref_delta_present[i]) ref[i] = header.ref_delta[i];
  }
  for (int i = 0; i < 2; ++i) {
    if (header.mode_delta_present[i]) mode[i] = header.mode_delta[i];
  }
}

void nv_vp9_default_context(FrameContext* fc) {
  FrameContext& f = *fc;
  for (int i = 0; i < BLOCK_SIZE_GROUPS; ++i)
    for (int j = 0; j < INTRA_MODES - 1; ++j) f.y_mode_prob[i][j] = default_if_y_probs[i][j];
  for (int i = 0; i < INTRA_MODES; ++i)
    for (int j = 0; j < INTRA_MODES - 1; ++j) f.uv_mode_prob[i][j] = default_if_uv_probs[i][j];
  for (int i = 0; i < PARTITION_CONTEXTS; ++i)
    for (int j = 0; j < PARTITION_TYPES - 1; ++j) f.partition_prob[i][j] = default_partition_probs[i][j];
  const uint8_t (*const coef[TX_SIZES])[REF_TYPES][COEF_BANDS][COEFF_CONTEXTS][UNCONSTRAINED_NODES] = {
      default_coef_probs_4x4, default_coef_probs_8x8, default_coef_probs_16x16, default_coef_probs_32x32};
  for (int t = 0; t < TX_SIZES; ++t)
    for (int i = 0; i < PLANE_TYPES; ++i)
      for (int j = 0; j < REF_TYPES; ++j)
        for (int k = 0; k < COEF_BANDS; ++k)
          for (int l = 0; l < COEFF_CONTEXTS; ++l)
            for (int m = 0; m < UNCONSTRAINED_NODES; ++m) f.coef_probs[t][i][j][k][l][m] = coef[t][i][j][k][l][m];
  for (int i = 0; i < SWITCHABLE_FILTER_CONTEXTS; ++i)
    for (int j = 0; j < SWITCHABLE_FILTERS - 1; ++j) f.switchable_interp_prob[i][j] = default_switchable_interp_prob[i][j];
  for (int i = 0; i < INTER_MODE_CONTEXTS; ++i)
    for (int j = 0; j < INTER_MODES - 1; ++j) f.inter_mode_probs[i][j] = default_inter_mode_probs[i][j];
  for (int i = 0; i < INTRA_INTER_CONTEXTS; ++i) f.intra_inter_prob[i] = default_intra_inter_p[i];
  for (int i = 0; i < COMP_INTER_CONTEXTS; ++i) f.comp_inter_prob[i] = default_comp_inter_p[i];
  for (int i = 0; i < REF_CONTEXTS; ++i) {
    f.single_ref_prob[i][0] = default_single_ref_p[i][0];
    f.single_ref_prob[i][1] = default_single_ref_p[i][1];
    f.comp_ref_prob[i] = default_comp_ref_p[i];
  }
  f.tx_probs = default_tx_probs;
  for (int i = 0; i < SKIP_CONTEXTS; ++i) f.skip_probs[i] = default_skip_probs[i];
  f.nmvc = default_nmv_context;
  f.initialized = true;
}

bool nv_vp9_read_compressed_header(ConstByteView data, const OffloadFrame& frame, FrameContext* fc, NvTegraVp9Compressed* out) {
  BoolDecoder r;
  if (!r.init(data)) [[unlikely]] return false;
  FrameContext& f = *fc;
  Updater u(r);
  NvTegraVp9Compressed c;
  const bool lossless = frame.base_qindex == 0 && frame.y_dc_delta_q == 0 && frame.uv_dc_delta_q == 0 && frame.uv_ac_delta_q == 0;
  if (!lossless) {
    c.tx_mode = r.literal(2);
    if (c.tx_mode == ALLOW_32X32) c.tx_mode += r.bit();
  }
  if (c.tx_mode == TX_MODE_SELECT) {
    for (int i = 0; i < TX_SIZE_CONTEXTS; ++i) u.diff(&f.tx_probs.p8x8[i][0]);
    for (int i = 0; i < TX_SIZE_CONTEXTS; ++i)
      for (int j = 0; j < TX_SIZES - 2; ++j) u.diff(&f.tx_probs.p16x16[i][j]);
    for (int i = 0; i < TX_SIZE_CONTEXTS; ++i)
      for (int j = 0; j < TX_SIZES - 1; ++j) u.diff(&f.tx_probs.p32x32[i][j]);
  }
  const int max_tx = tx_mode_to_biggest_tx_size[c.tx_mode];
  for (int t = TX_4X4; t <= max_tx; ++t) {
    if (!r.bit()) continue;
    for (int i = 0; i < PLANE_TYPES; ++i)
      for (int j = 0; j < REF_TYPES; ++j)
        for (int k = 0; k < COEF_BANDS; ++k)
          for (int l = 0; l < band_contexts(k); ++l)
            for (int m = 0; m < UNCONSTRAINED_NODES; ++m) u.diff(&f.coef_probs[t][i][j][k][l][m]);
  }
  for (int i = 0; i < SKIP_CONTEXTS; ++i) u.diff(&f.skip_probs[i]);
  const bool intra = frame.info.key_frame || frame.info.intra_only;
  if (!intra) {
    for (int i = 0; i < INTER_MODE_CONTEXTS; ++i)
      for (int j = 0; j < INTER_MODES - 1; ++j) u.diff(&f.inter_mode_probs[i][j]);
    if (frame.interp_filter == SWITCHABLE)
      for (int i = 0; i < SWITCHABLE_FILTER_CONTEXTS; ++i)
        for (int j = 0; j < SWITCHABLE_FILTERS - 1; ++j) u.diff(&f.switchable_interp_prob[i][j]);
    for (int i = 0; i < INTRA_INTER_CONTEXTS; ++i) u.diff(&f.intra_inter_prob[i]);
    // reference_mode (6.3.12): compound prediction needs references of both sign biases.
    const bool compound_allowed = frame.sign_bias[1] != frame.sign_bias[0] || frame.sign_bias[2] != frame.sign_bias[0];
    if (compound_allowed) c.reference_mode = r.bit() ? (r.bit() ? 2 : 1) : 0;
    if (c.reference_mode != 0) {
      // (sign_bias[] is LAST, GOLDEN, ALTREF)
      if (frame.sign_bias[0] == frame.sign_bias[1]) {
        c.comp_fixed_ref = ALTREF_FRAME;
        c.comp_var_ref[0] = LAST_FRAME;
        c.comp_var_ref[1] = GOLDEN_FRAME;
      } else if (frame.sign_bias[0] == frame.sign_bias[2]) {
        c.comp_fixed_ref = GOLDEN_FRAME;
        c.comp_var_ref[0] = LAST_FRAME;
        c.comp_var_ref[1] = ALTREF_FRAME;
      } else {
        c.comp_fixed_ref = LAST_FRAME;
        c.comp_var_ref[0] = GOLDEN_FRAME;
        c.comp_var_ref[1] = ALTREF_FRAME;
      }
    }
    if (c.reference_mode == 2)
      for (int i = 0; i < COMP_INTER_CONTEXTS; ++i) u.diff(&f.comp_inter_prob[i]);
    if (c.reference_mode != 1)
      for (int i = 0; i < REF_CONTEXTS; ++i) {
        u.diff(&f.single_ref_prob[i][0]);
        u.diff(&f.single_ref_prob[i][1]);
      }
    if (c.reference_mode != 0)
      for (int i = 0; i < REF_CONTEXTS; ++i) u.diff(&f.comp_ref_prob[i]);
    for (int i = 0; i < BLOCK_SIZE_GROUPS; ++i)
      for (int j = 0; j < INTRA_MODES - 1; ++j) u.diff(&f.y_mode_prob[i][j]);
    for (int i = 0; i < PARTITION_CONTEXTS; ++i)
      for (int j = 0; j < PARTITION_TYPES - 1; ++j) u.diff(&f.partition_prob[i][j]);
    NmvContext& mv = f.nmvc;
    for (int j = 0; j < MV_JOINTS - 1; ++j) u.mv(&mv.joints[j]);
    for (NmvComponent& comp : mv.comps) {
      u.mv(&comp.sign);
      for (int j = 0; j < MV_CLASSES - 1; ++j) u.mv(&comp.classes[j]);
      for (int j = 0; j < CLASS0_SIZE - 1; ++j) u.mv(&comp.class0[j]);
      for (int j = 0; j < MV_OFFSET_BITS; ++j) u.mv(&comp.bits[j]);
    }
    for (NmvComponent& comp : mv.comps) {
      for (int j = 0; j < CLASS0_SIZE; ++j)
        for (int k = 0; k < MV_FP_SIZE - 1; ++k) u.mv(&comp.class0_fp[j][k]);
      for (int k = 0; k < MV_FP_SIZE - 1; ++k) u.mv(&comp.fp[k]);
    }
    if (frame.hp_mv) {
      for (NmvComponent& comp : mv.comps) {
        u.mv(&comp.class0_hp);
        u.mv(&comp.hp);
      }
    }
  }
  if (r.error() || u.bad()) [[unlikely]] return false;
  *out = c;
  return true;
}

void nv_vp9_adapt(const FrameContext& pre, const FrameCounts& counts, const OffloadFrame& frame, int tx_mode, bool last_key, FrameContext* fc) {
  FrameContext& f = *fc;
  const bool intra = frame.info.key_frame || frame.info.intra_only;
  // The coefficients (8.4.3): count saturation 24, update factor 112, or 128 for the frame after a key frame.
  const unsigned update_factor = !intra && last_key ? 128 : 112;
  for (int t = 0; t < TX_SIZES; ++t)
    for (int i = 0; i < PLANE_TYPES; ++i)
      for (int j = 0; j < REF_TYPES; ++j)
        for (int k = 0; k < COEF_BANDS; ++k)
          for (int l = 0; l < band_contexts(k); ++l) {
            const unsigned* c = counts.coef[t][i][j][k][l];
            const unsigned eob = counts.eob_branch[t][i][j][k][l];
            // (eob counts the blocks that reached the node; the engine's counts are trusted only as far as an unsigned difference goes)
            const unsigned branch[UNCONSTRAINED_NODES][2] = {{c[3], eob - c[3]}, {c[0], c[1] + c[2]}, {c[1], c[2]}};
            for (int m = 0; m < UNCONSTRAINED_NODES; ++m) f.coef_probs[t][i][j][k][l][m] = merge_probs(pre.coef_probs[t][i][j][k][l][m], branch[m], 24, update_factor);
          }
  if (intra) return;
  // The modes (8.4.4).
  for (int i = 0; i < INTRA_INTER_CONTEXTS; ++i) f.intra_inter_prob[i] = mode_mv_merge_probs(pre.intra_inter_prob[i], counts.intra_inter[i]);
  for (int i = 0; i < COMP_INTER_CONTEXTS; ++i) f.comp_inter_prob[i] = mode_mv_merge_probs(pre.comp_inter_prob[i], counts.comp_inter[i]);
  for (int i = 0; i < REF_CONTEXTS; ++i) {
    f.comp_ref_prob[i] = mode_mv_merge_probs(pre.comp_ref_prob[i], counts.comp_ref[i]);
    for (int j = 0; j < 2; ++j) f.single_ref_prob[i][j] = mode_mv_merge_probs(pre.single_ref_prob[i][j], counts.single_ref[i][j]);
  }
  for (int i = 0; i < INTER_MODE_CONTEXTS; ++i) (void)tree_merge(0, vp9_inter_mode_tree, pre.inter_mode_probs[i], counts.inter_mode[i], f.inter_mode_probs[i]);
  for (int i = 0; i < BLOCK_SIZE_GROUPS; ++i) (void)tree_merge(0, vp9_intra_mode_tree, pre.y_mode_prob[i], counts.y_mode[i], f.y_mode_prob[i]);
  for (int i = 0; i < INTRA_MODES; ++i) (void)tree_merge(0, vp9_intra_mode_tree, pre.uv_mode_prob[i], counts.uv_mode[i], f.uv_mode_prob[i]);
  for (int i = 0; i < PARTITION_CONTEXTS; ++i) (void)tree_merge(0, vp9_partition_tree, pre.partition_prob[i], counts.partition[i], f.partition_prob[i]);
  if (frame.interp_filter == SWITCHABLE)
    for (int i = 0; i < SWITCHABLE_FILTER_CONTEXTS; ++i)
      (void)tree_merge(0, vp9_switchable_interp_tree, pre.switchable_interp_prob[i], counts.switchable_interp[i], f.switchable_interp_prob[i]);
  if (tx_mode == TX_MODE_SELECT) {
    for (int i = 0; i < TX_SIZE_CONTEXTS; ++i) {
      const unsigned* c8 = counts.tx.p8x8[i];
      const unsigned* c16 = counts.tx.p16x16[i];
      const unsigned* c32 = counts.tx.p32x32[i];
      const unsigned b8[1][2] = {{c8[0], c8[1]}};
      const unsigned b16[2][2] = {{c16[0], c16[1] + c16[2]}, {c16[1], c16[2]}};
      const unsigned b32[3][2] = {{c32[0], c32[1] + c32[2] + c32[3]}, {c32[1], c32[2] + c32[3]}, {c32[2], c32[3]}};
      f.tx_probs.p8x8[i][0] = mode_mv_merge_probs(pre.tx_probs.p8x8[i][0], b8[0]);
      for (int j = 0; j < 2; ++j) f.tx_probs.p16x16[i][j] = mode_mv_merge_probs(pre.tx_probs.p16x16[i][j], b16[j]);
      for (int j = 0; j < 3; ++j) f.tx_probs.p32x32[i][j] = mode_mv_merge_probs(pre.tx_probs.p32x32[i][j], b32[j]);
    }
  }
  for (int i = 0; i < SKIP_CONTEXTS; ++i) f.skip_probs[i] = mode_mv_merge_probs(pre.skip_probs[i], counts.skip[i]);
  // The motion vectors (8.4.4 adapt_probs for the MV syntax elements).
  (void)tree_merge(0, vp9_mv_joint_tree, pre.nmvc.joints, counts.mv_joints, f.nmvc.joints);
  for (int i = 0; i < 2; ++i) {
    NmvComponent& comp = f.nmvc.comps[i];
    const NmvComponent& p = pre.nmvc.comps[i];
    const NmvComponentCounts& c = counts.mv_comps[i];
    comp.sign = mode_mv_merge_probs(p.sign, c.sign);
    (void)tree_merge(0, vp9_mv_class_tree, p.classes, c.classes, comp.classes);
    (void)tree_merge(0, vp9_mv_class0_tree, p.class0, c.class0, comp.class0);
    for (int j = 0; j < MV_OFFSET_BITS; ++j) comp.bits[j] = mode_mv_merge_probs(p.bits[j], c.bits[j]);
    for (int j = 0; j < CLASS0_SIZE; ++j) (void)tree_merge(0, vp9_mv_fp_tree, p.class0_fp[j], c.class0_fp[j], comp.class0_fp[j]);
    (void)tree_merge(0, vp9_mv_fp_tree, p.fp, c.fp, comp.fp);
    if (frame.hp_mv) {
      comp.class0_hp = mode_mv_merge_probs(p.class0_hp, c.class0_hp);
      comp.hp = mode_mv_merge_probs(p.hp, c.hp);
    }
  }
}

// The layout (status file, E10c): a probability list of the decoder's that is longer than the engine's row (9 intra-mode probabilities against rows of
// 8) continues in the "B" array; rows longer than the list (3 coefficient or inter-mode probabilities in rows of 4) are padded with zero. The two
// partition tables are the intra frames' fixed one (index 0) and the frame context's (index 1). The kf_* tables are the fixed key-frame tables.
bool nv_vp9_write_probabilities(const FrameContext& fc, const Segmentation& seg, ByteView out) {
  if (out.size() < P::kSize) [[unlikely]] return false;
  ByteView s = out.first(P::kSize);
  s.fill(0);
  Writer w(s);
  for (int a = 0; a < INTRA_MODES; ++a)
    for (int l = 0; l < INTRA_MODES; ++l) {
      const uint32_t i = static_cast<uint32_t>(a * INTRA_MODES + l);
      w.row(P::kf_bmode_prob.offset + i * 8, vp9_kf_y_mode_prob[a][l], 8);
      w.put(P::kf_bmode_probB.offset + i, vp9_kf_y_mode_prob[a][l][8]);
    }
  w.row(P::mb_segment_tree_probs.offset, seg.tree_probs, SEG_TREE_PROBS);
  w.row(P::segment_pred_probs.offset, seg.pred_probs, PREDICTION_PROBS);
  for (uint32_t m = 0; m < INTRA_MODES; ++m) {
    w.row(P::kf_uv_mode_prob.offset + m * 8, vp9_kf_uv_mode_prob[m], 8);
    w.put(P::kf_uv_mode_probB.offset + m, vp9_kf_uv_mode_prob[m][8]);
  }
  const uint32_t a = P::a.offset;
  for (uint32_t i = 0; i < INTER_MODE_CONTEXTS; ++i) w.row(a + A::inter_mode_prob.offset + i * 4, fc.inter_mode_probs[i], INTER_MODES - 1);
  w.row(a + A::intra_inter_prob.offset, fc.intra_inter_prob, INTRA_INTER_CONTEXTS);
  for (uint32_t m = 0; m < INTRA_MODES; ++m) {
    w.row(a + A::uv_mode_prob.offset + m * 8, fc.uv_mode_prob[m], 8);
    w.put(a + A::uv_mode_probB.offset + m, fc.uv_mode_prob[m][8]);
  }
  for (uint32_t i = 0; i < TX_SIZE_CONTEXTS; ++i) {
    w.put(a + A::tx8x8_prob.offset + i, fc.tx_probs.p8x8[i][0]);
    w.row(a + A::tx16x16_prob.offset + i * 2, fc.tx_probs.p16x16[i], 2);
    w.row(a + A::tx32x32_prob.offset + i * 3, fc.tx_probs.p32x32[i], 3);
  }
  for (uint32_t g = 0; g < BLOCK_SIZE_GROUPS; ++g) {
    w.row(a + A::sb_ymode_prob.offset + g * 8, fc.y_mode_prob[g], 8);
    w.put(a + A::sb_ymode_probB.offset + g, fc.y_mode_prob[g][8]);
  }
  for (uint32_t i = 0; i < PARTITION_CONTEXTS; ++i) {
    w.row(a + A::partition_prob.offset + i * 4, vp9_kf_partition_probs[i], PARTITION_TYPES - 1);
    w.row(a + A::partition_prob.offset + (PARTITION_CONTEXTS + i) * 4, fc.partition_prob[i], PARTITION_TYPES - 1);
  }
  for (uint32_t i = 0; i < SWITCHABLE_FILTER_CONTEXTS; ++i) w.row(a + A::switchable_interp_prob.offset + i * 2, fc.switchable_interp_prob[i], 2);
  w.row(a + A::comp_inter_prob.offset, fc.comp_inter_prob, COMP_INTER_CONTEXTS);
  w.row(a + A::mbskip_probs.offset, fc.skip_probs, SKIP_CONTEXTS);
  const uint32_t mv = a + A::nmvc.offset;
  w.row(mv + N::joints.offset, fc.nmvc.joints, MV_JOINTS - 1);
  for (uint32_t c = 0; c < 2; ++c) {
    const NmvComponent& comp = fc.nmvc.comps[c];
    w.put(mv + N::sign.offset + c, comp.sign);
    w.put(mv + N::class0.offset + c, comp.class0[0]);
    w.row(mv + N::fp.offset + c * 3, comp.fp, MV_FP_SIZE - 1);
    w.put(mv + N::class0_hp.offset + c, comp.class0_hp);
    w.put(mv + N::hp.offset + c, comp.hp);
    w.row(mv + N::classes.offset + c * 10, comp.classes, MV_CLASSES - 1);
    for (uint32_t j = 0; j < CLASS0_SIZE; ++j) w.row(mv + N::class0_fp.offset + (c * 2 + j) * 3, comp.class0_fp[j], MV_FP_SIZE - 1);
    w.row(mv + N::bits.offset + c * 10, comp.bits, MV_OFFSET_BITS);
  }
  for (uint32_t i = 0; i < REF_CONTEXTS; ++i) w.row(a + A::single_ref_prob.offset + i * 2, fc.single_ref_prob[i], 2);
  w.row(a + A::comp_ref_prob.offset, fc.comp_ref_prob, REF_CONTEXTS);
  const uint32_t coef[TX_SIZES] = {A::probCoeffs.offset, A::probCoeffs8x8.offset, A::probCoeffs16x16.offset, A::probCoeffs32x32.offset};
  for (uint32_t t = 0; t < TX_SIZES; ++t) {
    uint32_t at = a + coef[t];
    for (int i = 0; i < PLANE_TYPES; ++i)
      for (int j = 0; j < REF_TYPES; ++j)
        for (int k = 0; k < COEF_BANDS; ++k)
          for (int l = 0; l < COEFF_CONTEXTS; ++l) {
            w.row(at, fc.coef_probs[t][i][j][k][l], UNCONSTRAINED_NODES);
            at += 4;
          }
  }
  return true;
}

bool nv_vp9_read_counts(ConstByteView counts, FrameCounts* out) {
  if (counts.size() < C::kSize) [[unlikely]] return false;
  const Reader r(counts.first(C::kSize));
  FrameCounts& f = *out;
  // inter_mode_counts holds the branch counts of the three nodes of the inter-mode tree (ZERO | rest, NEAREST | rest, NEAR | NEW); the decoder's are
  // per mode (indexed NEAREST, NEAR, ZERO, NEW).
  for (uint32_t i = 0; i < INTER_MODE_CONTEXTS; ++i) {
    const uint32_t at = C::inter_mode_counts.offset + i * 24;
    f.inter_mode[i][INTER_OFFSET(ZEROMV)] = r.u32(at);
    f.inter_mode[i][INTER_OFFSET(NEARESTMV)] = r.u32(at + 8);
    f.inter_mode[i][INTER_OFFSET(NEARMV)] = r.u32(at + 16);
    f.inter_mode[i][INTER_OFFSET(NEWMV)] = r.u32(at + 20);
  }
  for (uint32_t i = 0; i < BLOCK_SIZE_GROUPS; ++i) r.row(C::sb_ymode_counts.offset + i * 40, f.y_mode[i], INTRA_MODES);
  for (uint32_t i = 0; i < INTRA_MODES; ++i) r.row(C::uv_mode_counts.offset + i * 40, f.uv_mode[i], INTRA_MODES);
  for (uint32_t i = 0; i < PARTITION_CONTEXTS; ++i) r.row(C::partition_counts.offset + i * 16, f.partition[i], PARTITION_TYPES);
  for (uint32_t i = 0; i < SWITCHABLE_FILTER_CONTEXTS; ++i) r.row(C::switchable_interp_counts.offset + i * 12, f.switchable_interp[i], SWITCHABLE_FILTERS);
  for (uint32_t i = 0; i < INTRA_INTER_CONTEXTS; ++i) r.row(C::intra_inter_count.offset + i * 8, f.intra_inter[i], 2);
  for (uint32_t i = 0; i < COMP_INTER_CONTEXTS; ++i) r.row(C::comp_inter_count.offset + i * 8, f.comp_inter[i], 2);
  for (uint32_t i = 0; i < REF_CONTEXTS; ++i) {
    for (uint32_t j = 0; j < 2; ++j) r.row(C::single_ref_count.offset + (i * 2 + j) * 8, f.single_ref[i][j], 2);
    r.row(C::comp_ref_count.offset + i * 8, f.comp_ref[i], 2);
  }
  for (uint32_t i = 0; i < TX_SIZE_CONTEXTS; ++i) {
    r.row(C::tx32x32_count.offset + i * 16, f.tx.p32x32[i], TX_SIZES);
    r.row(C::tx16x16_count.offset + i * 12, f.tx.p16x16[i], TX_SIZES - 1);
    r.row(C::tx8x8_count.offset + i * 8, f.tx.p8x8[i], TX_SIZES - 2);
  }
  for (uint32_t i = 0; i < SKIP_CONTEXTS; ++i) r.row(C::mbskip_count.offset + i * 8, f.skip[i], 2);
  const uint32_t mv = C::nmvcount.offset;
  r.row(mv + NC::joints.offset, f.mv_joints, MV_JOINTS);
  for (uint32_t c = 0; c < 2; ++c) {
    NmvComponentCounts& comp = f.mv_comps[c];
    r.row(mv + NC::sign.offset + c * 8, comp.sign, 2);
    r.row(mv + NC::classes.offset + c * 44, comp.classes, MV_CLASSES);
    r.row(mv + NC::class0.offset + c * 8, comp.class0, CLASS0_SIZE);
    for (uint32_t j = 0; j < MV_OFFSET_BITS; ++j) r.row(mv + NC::bits.offset + (c * MV_OFFSET_BITS + j) * 8, comp.bits[j], 2);
    for (uint32_t j = 0; j < CLASS0_SIZE; ++j) r.row(mv + NC::class0_fp.offset + (c * 2 + j) * 16, comp.class0_fp[j], MV_FP_SIZE);
    r.row(mv + NC::fp.offset + c * 16, comp.fp, MV_FP_SIZE);
    r.row(mv + NC::class0_hp.offset + c * 8, comp.class0_hp, 2);
    r.row(mv + NC::hp.offset + c * 8, comp.hp, 2);
  }
  const uint32_t coef[TX_SIZES] = {C::countCoeffs.offset, C::countCoeffs8x8.offset, C::countCoeffs16x16.offset, C::countCoeffs32x32.offset};
  for (uint32_t t = 0; t < TX_SIZES; ++t) {
    uint32_t at = coef[t];
    for (int i = 0; i < PLANE_TYPES; ++i)
      for (int j = 0; j < REF_TYPES; ++j)
        for (int k = 0; k < COEF_BANDS; ++k)
          for (int l = 0; l < COEFF_CONTEXTS; ++l) {
            r.row(at, f.coef[t][i][j][k][l], UNCONSTRAINED_NODES + 1);
            at += 16;
          }
  }
  // countEobs[tx][plane][ref][band][context]
  uint32_t at = C::countEobs.offset;
  for (int t = 0; t < TX_SIZES; ++t)
    for (int i = 0; i < PLANE_TYPES; ++i)
      for (int j = 0; j < REF_TYPES; ++j)
        for (int k = 0; k < COEF_BANDS; ++k) {
          r.row(at, f.eob_branch[t][i][j][k], COEFF_CONTEXTS);
          at += 4 * COEFF_CONTEXTS;
        }
  return true;
}

bool nv_vp9_tiles(ConstByteView tile_data, int log2_tile_cols, int log2_tile_rows, ArrayView<NvTegraVp9Tile> out, uint32_t* count) {
  if (log2_tile_cols < 0 || log2_tile_cols > 6 || log2_tile_rows < 0 || log2_tile_rows > 2) [[unlikely]] return false;
  const uint32_t tiles = (1u << log2_tile_cols) << log2_tile_rows;
  if (tiles > out.size() || tile_data.size() > 0xFFFFFFFFull) [[unlikely]] return false;
  uint64_t at = 0;
  for (uint32_t t = 0; t < tiles; ++t) {
    const bool last = t + 1 == tiles;
    uint64_t size = tile_data.size() - at;
    if (!last) {
      ConstByteView marker;
      if (!tile_data.try_subview(at, 4, &marker)) [[unlikely]] return false;
      size = uint64_t{marker[0]} << 24 | uint64_t{marker[1]} << 16 | uint64_t{marker[2]} << 8 | marker[3];
      at += 4;
      if (size > tile_data.size() - at) [[unlikely]] return false;
    }
    if (size == 0) [[unlikely]] return false;
    out[t].offset = static_cast<uint32_t>(at);
    out[t].bytes = static_cast<uint32_t>(size);
    at += size;
  }
  *count = tiles;
  return true;
}

}  // namespace hardware::nv_tegra
