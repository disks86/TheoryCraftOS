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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayResources.hpp"

namespace hardware::qcom_display {

namespace {
constexpr uint8_t kFree = ResourceManager::kNoOwner;
constexpr bool in_range(uint8_t id) { return id < ResourceManager::kMaxBlocks; }
// A block is available when it is free, or, while classifying a failure (`any`), when it merely exists.
constexpr bool available(uint8_t owner, bool any) { return any || owner == kFree; }
}  // namespace

uint32_t DisplayResources::dsc_mask() const {
  uint32_t mask = 0;
  for (uint8_t id : dsc)
    if (in_range(id)) mask |= 1u << id;
  return mask;
}

uint32_t DisplayResources::cwb_mask() const {
  uint32_t mask = 0;
  for (uint8_t id : cwb)
    if (in_range(id)) mask |= 1u << id;
  return mask;
}

bool split_plane(const Catalog& catalog, uint32_t src_w, uint32_t dst_x, uint32_t dst_w, uint32_t mixer_width, PlaneSplit* out) {
  *out = PlaneSplit{1, src_w, dst_w, 0, 0};
  if (src_w == 0 || dst_w == 0) [[unlikely]] return false;
  const uint32_t max_width = catalog.caps->max_linewidth;
  const uint64_t dst_end = uint64_t{dst_x} + dst_w;
  const bool crosses = mixer_width != 0 && dst_x < mixer_width && dst_end > mixer_width;
  if (!crosses && src_w <= max_width) return true;
  PlaneSplit split{2, 0, 0, 0, 0};
  if (crosses) {
    // Split at the mixer boundary; the source follows the destination in proportion.
    split.left_dst_w = mixer_width - dst_x;
    split.left_src_w = static_cast<uint32_t>(uint64_t{src_w} * split.left_dst_w / dst_w);
  } else {
    split.left_src_w = src_w / 2;
    split.left_dst_w = static_cast<uint32_t>(uint64_t{dst_w} * split.left_src_w / src_w);
  }
  split.right_src_w = src_w - split.left_src_w;
  split.right_dst_w = dst_w - split.left_dst_w;
  const bool fits = split.left_src_w != 0 && split.right_src_w != 0 && split.left_dst_w != 0 && split.right_dst_w != 0 &&
                    split.left_src_w <= max_width && split.right_src_w <= max_width;
  if (!fits) [[unlikely]] return false;
  *out = split;
  return true;
}

ResourceManager::ResourceManager(const Catalog& catalog) : catalog_(catalog) {
  for (uint32_t i = 0; i < kMaxBlocks; ++i) ctl_[i] = lm_[i] = pingpong_[i] = dspp_[i] = dsc_[i] = merge_3d_[i] = cwb_[i] = kFree;
  for (uint32_t i = 0; i < kSsppIdCount; ++i) pipe_[i] = rect1_[i] = kFree;
}

bool ResourceManager::holds_anything(uint8_t owner) const {
  bool held = cdm_ == owner;
  for (uint32_t i = 0; i < kMaxBlocks; ++i)
    held |= ctl_[i] == owner || lm_[i] == owner || pingpong_[i] == owner || dspp_[i] == owner || dsc_[i] == owner || merge_3d_[i] == owner ||
            cwb_[i] == owner;
  for (uint32_t i = 0; i < kSsppIdCount; ++i) held |= pipe_[i] == owner || rect1_[i] == owner;
  return held;
}

bool ResourceManager::mixer_usable(const LmConfig& lm, bool dspp) const {
  // Each LM brings its fixed PINGPONG, and its DSPP when colour management is wanted (12.8).
  if (!in_range(lm.id) || !in_range(lm.pingpong) || catalog_.find_pingpong(lm.pingpong) == nullptr) return false;
  if (dspp && (!in_range(lm.dspp) || catalog_.find_dspp(lm.dspp) == nullptr)) return false;
  return true;
}

RmError ResourceManager::pick_mixers(const ResourceRequest& request, DisplayResources* res) const {
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const bool any = pass == 1;
    for (const LmConfig& primary : catalog_.lm) {
      if (!mixer_usable(primary, request.dspp)) continue;
      const bool primary_free = available(lm_[primary.id], any) && available(pingpong_[primary.pingpong], any) &&
                                (!request.dspp || available(dspp_[primary.dspp], any));
      if (!primary_free) continue;
      if (request.mixers == 1) {
        if (any) return RmError::Busy;
        res->lm[0] = primary.id, res->pingpong[0] = primary.pingpong, res->dspp[0] = request.dspp ? primary.dspp : kNoBlock;
        return RmError::None;
      }
      // The peer is the primary's lm_pair and must have a higher index.
      const LmConfig* peer = catalog_.find_lm(primary.pair);
      if (peer == nullptr || peer->id <= primary.id || !mixer_usable(*peer, request.dspp)) continue;
      const bool peer_free = available(lm_[peer->id], any) && available(pingpong_[peer->pingpong], any) &&
                             (!request.dspp || available(dspp_[peer->dspp], any));
      if (!peer_free) continue;
      // MERGE_3D: the block of the PINGPONG pair.
      uint8_t merge = kNoBlock;
      if (request.merge_3d) {
        const PingpongConfig* pp0 = catalog_.find_pingpong(primary.pingpong);
        const PingpongConfig* pp1 = catalog_.find_pingpong(peer->pingpong);
        merge = pp0->merge_3d;
        if (merge == kNoBlock || pp1->merge_3d != merge || !in_range(merge) || catalog_.find_merge_3d(merge) == nullptr) continue;
        if (!available(merge_3d_[merge], any)) continue;
      }
      if (any) return RmError::Busy;
      res->lm[0] = primary.id, res->pingpong[0] = primary.pingpong, res->dspp[0] = request.dspp ? primary.dspp : kNoBlock;
      res->lm[1] = peer->id, res->pingpong[1] = peer->pingpong, res->dspp[1] = request.dspp ? peer->dspp : kNoBlock;
      res->merge_3d = merge;
      return RmError::None;
    }
  }
  return RmError::NoSuchBlock;
}

RmError ResourceManager::pick_dsc(const ResourceRequest& request, DisplayResources* res) const {
  if (request.dsc == 0) return RmError::None;
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const bool any = pass == 1;
    if (request.dsc == 1) {
      // One encoder: the parity of its PINGPONG.
      for (const DscConfig& dsc : catalog_.dsc) {
        if (!in_range(dsc.id) || (dsc.id & 1u) != (res->pingpong[0] & 1u) || !available(dsc_[dsc.id], any)) continue;
        if (any) return RmError::Busy;
        res->dsc[0] = dsc.id;
        return RmError::None;
      }
      continue;
    }
    // A pair starting at an even index; the even one fed by an even PINGPONG, the odd one by an odd PINGPONG.
    if ((res->pingpong[0] & 1u) != 0 || (res->pingpong[1] & 1u) != 1) return RmError::NoSuchBlock;
    for (const DscConfig& dsc : catalog_.dsc) {
      if (!in_range(dsc.id) || (dsc.id & 1u) != 0 || !in_range(dsc.id + 1) || catalog_.find_dsc(dsc.id + 1) == nullptr) continue;
      if (!available(dsc_[dsc.id], any) || !available(dsc_[dsc.id + 1], any)) continue;
      if (any) return RmError::Busy;
      res->dsc[0] = dsc.id, res->dsc[1] = static_cast<uint8_t>(dsc.id + 1);
      return RmError::None;
    }
  }
  return RmError::NoSuchBlock;
}

RmError ResourceManager::pick_cwb(DisplayResources* res) const {
  // Odd mixers use odd CWB muxes, even mixers even ones.
  bool exists = true, busy = false;
  for (uint32_t m = 0; m < res->mixers; ++m) {
    uint8_t chosen = kNoBlock;
    bool found_any = false;
    for (const CwbConfig& cwb : catalog_.cwb) {
      if (!in_range(cwb.id) || (cwb.id & 1u) != (res->lm[m] & 1u) || (m == 1 && cwb.id == res->cwb[0])) continue;
      found_any = true;
      if (cwb_[cwb.id] == kFree) {
        chosen = cwb.id;
        break;
      }
    }
    exists &= found_any;
    busy |= found_any && chosen == kNoBlock;
    res->cwb[m] = chosen;
  }
  if (!exists) [[unlikely]] return RmError::NoSuchBlock;
  if (busy) [[unlikely]] return RmError::Busy;
  return RmError::None;
}

RmError ResourceManager::reserve(uint8_t owner, const ResourceRequest& request, DisplayResources* out) {
  *out = DisplayResources{};
  const bool shape_ok = owner != kNoOwner && (request.mixers == 1 || request.mixers == 2) && (request.dsc == 0 || request.dsc == request.mixers) &&
                        (!request.merge_3d || request.mixers == 2);
  if (!shape_ok) [[unlikely]] return RmError::BadArgument;
  if (holds_anything(owner)) [[unlikely]] return RmError::BadArgument;
  DisplayResources res;
  res.mixers = request.mixers;

  // CTL: any free one; DPU < 5 split display needs the split-display feature.
  const bool need_split = request.split_ctl && !catalog_.ctl_v1();
  bool ctl_exists = false;
  for (const CtlConfig& ctl : catalog_.ctl) {
    if (!in_range(ctl.id) || (need_split && (ctl.features & feature::kCtlSplitDisplay) == 0)) continue;
    ctl_exists = true;
    if (ctl_[ctl.id] == kFree) {
      res.ctl = ctl.id;
      break;
    }
  }
  if (res.ctl == kNoBlock) [[unlikely]] return ctl_exists ? RmError::Busy : RmError::NoSuchBlock;

  RmError error = pick_mixers(request, &res);
  if (error != RmError::None) [[unlikely]] return error;
  error = pick_dsc(request, &res);
  if (error != RmError::None) [[unlikely]] return error;
  if (request.cwb) {
    error = pick_cwb(&res);
    if (error != RmError::None) [[unlikely]] return error;
  }
  if (request.cdm) {
    if (catalog_.cdm.len == 0) [[unlikely]] return RmError::NoSuchBlock;
    if (cdm_ != kFree) [[unlikely]] return RmError::Busy;
    res.cdm = true;
  }

  // Everything was found: take it.
  ctl_[res.ctl] = owner;
  for (uint32_t m = 0; m < res.mixers; ++m) {
    lm_[res.lm[m]] = owner;
    pingpong_[res.pingpong[m]] = owner;
    if (res.dspp[m] != kNoBlock) dspp_[res.dspp[m]] = owner;
    if (res.dsc[m] != kNoBlock) dsc_[res.dsc[m]] = owner;
    if (res.cwb[m] != kNoBlock) cwb_[res.cwb[m]] = owner;
  }
  if (res.merge_3d != kNoBlock) merge_3d_[res.merge_3d] = owner;
  if (res.cdm) cdm_ = owner;
  *out = res;
  return RmError::None;
}

void ResourceManager::release(uint8_t owner) {
  if (owner == kNoOwner) [[unlikely]] return;
  uint8_t* const tables[] = {ctl_, lm_, pingpong_, dspp_, dsc_, merge_3d_, cwb_};
  for (uint8_t* table : tables)
    for (uint32_t i = 0; i < kMaxBlocks; ++i)
      if (table[i] == owner) table[i] = kFree;
  for (uint32_t i = 0; i < kSsppIdCount; ++i) {
    if (pipe_[i] == owner) pipe_[i] = kFree;
    if (rect1_[i] == owner) rect1_[i] = kFree;
  }
  if (cdm_ == owner) cdm_ = kFree;
}

RmError ResourceManager::reserve_pipe(uint8_t owner, const PipeNeeds& needs, SsppId* out) {
  if (owner == kNoOwner) [[unlikely]] return RmError::BadArgument;
  // Preference order of the pipe types for this plane.
  SsppType order[3];
  uint32_t count = 0;
  if (needs.yuv) {
    order[count++] = SsppType::Vig;
  } else if (needs.scaling) {
    order[count++] = SsppType::Rgb, order[count++] = SsppType::Vig;
  } else {
    order[count++] = SsppType::Dma, order[count++] = SsppType::Rgb, order[count++] = SsppType::Vig;
  }
  bool exists = false;
  for (uint32_t k = 0; k < count; ++k) {
    for (const SsppConfig& pipe : catalog_.sspp) {
      if (pipe.type != order[k] || (pipe.features & feature::kSsppCursor) != 0) continue;
      if (needs.scaling && pipe.scaler == ScalerKind::None) continue;
      if (needs.yuv && (pipe.features & (feature::kSsppCsc | feature::kSsppCsc10Bit)) == 0) continue;
      exists = true;
      const uint32_t index = static_cast<uint32_t>(pipe.id);
      if (pipe_[index] != kFree) continue;
      pipe_[index] = owner;
      *out = pipe.id;
      return RmError::None;
    }
  }
  return exists ? RmError::Busy : RmError::NoSuchBlock;
}

RmError ResourceManager::reserve_second_rect(uint8_t owner, SsppId pipe) {
  const uint32_t index = static_cast<uint32_t>(pipe);
  const SsppConfig* config = catalog_.find_sspp(pipe);
  if (config == nullptr) [[unlikely]] return RmError::NoSuchBlock;
  const bool multirect = (config->features & feature::kSsppSmartDmaV2) != 0 || config->rec0_rec1;
  if (!multirect) [[unlikely]] return RmError::NoSuchBlock;
  if (owner == kNoOwner || pipe_[index] != owner) [[unlikely]] return RmError::BadArgument;
  if (rect1_[index] != kFree) [[unlikely]] return RmError::Busy;
  rect1_[index] = owner;
  return RmError::None;
}

void ResourceManager::release_pipe(uint8_t owner, SsppId pipe) {
  const uint32_t index = static_cast<uint32_t>(pipe);
  if (index >= kSsppIdCount || pipe_[index] != owner) [[unlikely]] return;
  pipe_[index] = kFree;
  rect1_[index] = kFree;
}

}  // namespace hardware::qcom_display
