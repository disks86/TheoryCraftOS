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

// The DPU resource manager (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.8, 5.12, 12.1): which CTL, mixers, PINGPONGs, DSPPs, DSC
// encoders, MERGE_3D, CWB muxes, CDM and source pipes each display uses, by the allocation rules of the document; and how a plane
// that is too wide for one pipe, or crosses the boundary between two mixers, is split over two fetches.
//
// A reservation is all or nothing: either every block of a request is taken, or none is. Blocks are owned by a display number.
// The manager is not synchronized: the device's mode-set path owns it and serializes every call (one lock for all displays).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"

namespace hardware::qcom_display {

enum class RmError : uint8_t {
  None,
  BadArgument,   // a request the rules cannot express (three mixers, DSC count unlike the mixer count, MERGE_3D with one mixer, ...)
  Busy,          // the blocks exist but are taken by other displays
  NoSuchBlock,   // this DPU has no block that satisfies the rule (no CDM, no CTL with split display, ...)
};

struct ResourceRequest {
  uint8_t mixers = 1;        // 1, or 2 for a dual-mixer display (a primary LM and its lm_pair peer)
  bool dspp = false;         // colour management: each LM's DSPP
  uint8_t dsc = 0;           // 0, or one DSC per mixer
  bool merge_3d = false;     // two mixers into one INTF (needs two mixers)
  bool cdm = false;          // the single CDM (DP 4:2:0, YUV writeback)
  bool cwb = false;          // concurrent writeback: one CWB mux per mixer
  bool split_ctl = false;    // DPU < 5 split display: the CTL needs the split-display feature
};

struct DisplayResources {
  uint8_t ctl = kNoBlock;
  uint8_t mixers = 0;
  uint8_t lm[2] = {kNoBlock, kNoBlock};
  uint8_t pingpong[2] = {kNoBlock, kNoBlock};
  uint8_t dspp[2] = {kNoBlock, kNoBlock};
  uint8_t dsc[2] = {kNoBlock, kNoBlock};
  uint8_t cwb[2] = {kNoBlock, kNoBlock};
  uint8_t merge_3d = kNoBlock;
  bool cdm = false;
  // The CTL_DSC_ACTIVE / CTL_CWB_ACTIVE masks of these blocks.
  uint32_t dsc_mask() const;
  uint32_t cwb_mask() const;
};

// What a plane needs from its pipe.
struct PipeNeeds {
  bool yuv = false;       // a YUV format: a VIG pipe (CSC)
  bool scaling = false;   // a scaled plane: a pipe with a scaler (VIG, or RGB for RGB formats)
};

// 12.8: how a plane is fetched. `pipes` 1 or 2; for 2, the left fetch takes `left_src_w` source pixels into `left_dst_w` destination
// pixels and the right fetch the rest.
struct PlaneSplit {
  uint8_t pipes;
  uint32_t left_src_w, left_dst_w;
  uint32_t right_src_w, right_dst_w;
};
// `mixer_width` is the width of one mixer of the display (0 for a single-mixer display). False when even two fetches are too wide.
[[nodiscard]] bool split_plane(const Catalog& catalog, uint32_t src_w, uint32_t dst_x, uint32_t dst_w, uint32_t mixer_width, PlaneSplit* out);

class ResourceManager {
 public:
  static constexpr uint8_t kNoOwner = 0xff;
  static constexpr uint32_t kMaxBlocks = 16;

  explicit ResourceManager(const Catalog& catalog);

  // Every block of `request` for display `owner` (0 .. 0xfe), or nothing. A display that already holds blocks is BadArgument
  // (release first).
  [[nodiscard]] RmError reserve(uint8_t owner, const ResourceRequest& request, DisplayResources* out);
  // Every block and pipe the display holds.
  void release(uint8_t owner);

  // A free pipe for a plane: YUV needs a VIG pipe; scaling a VIG pipe, or an RGB pipe for RGB formats; otherwise DMA first, then RGB,
  // then VIG (the scaler pipes stay free for planes that need them). Cursor pipes are not handed out.
  [[nodiscard]] RmError reserve_pipe(uint8_t owner, const PipeNeeds& needs, SsppId* out);
  // Rectangle 1 of a multirect pipe the same display already holds (5.6.1).
  [[nodiscard]] RmError reserve_second_rect(uint8_t owner, SsppId pipe);
  void release_pipe(uint8_t owner, SsppId pipe);

  uint8_t lm_owner(uint8_t lm) const { return lm < kMaxBlocks ? lm_[lm] : kNoOwner; }
  uint8_t pipe_owner(SsppId pipe) const { return pipe_[static_cast<uint32_t>(pipe)]; }
  bool second_rect_taken(SsppId pipe) const { return rect1_[static_cast<uint32_t>(pipe)] != kNoOwner; }
  bool holds_anything(uint8_t owner) const;

 private:
  [[nodiscard]] RmError pick_mixers(const ResourceRequest& request, DisplayResources* res) const;
  [[nodiscard]] bool mixer_usable(const LmConfig& lm, bool dspp) const;
  [[nodiscard]] RmError pick_dsc(const ResourceRequest& request, DisplayResources* res) const;
  [[nodiscard]] RmError pick_cwb(DisplayResources* res) const;

  const Catalog& catalog_;
  uint8_t ctl_[kMaxBlocks], lm_[kMaxBlocks], pingpong_[kMaxBlocks], dspp_[kMaxBlocks], dsc_[kMaxBlocks], merge_3d_[kMaxBlocks], cwb_[kMaxBlocks];
  uint8_t pipe_[kSsppIdCount], rect1_[kSsppIdCount];
  uint8_t cdm_ = kNoOwner;
};

}  // namespace hardware::qcom_display
