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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCtl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

// The offsets and bits above against the tables generated from the DpuRegisters companion.
static_assert(ctl_reg::kTop == dpu_reg::ctl::kCtlTop && ctl_reg::kFlush == dpu_reg::ctl::kCtlFlush && ctl_reg::kStart == dpu_reg::ctl::kCtlStart);
static_assert(ctl_reg::kPrepare == dpu_reg::ctl::kCtlPrepare && ctl_reg::kSwReset == dpu_reg::ctl::kCtlSwReset);
static_assert(ctl_reg::layer_ext(0) == dpu_reg::ctl::kCtlLayerExtnOffset);
static_assert(ctl_reg::kMerge3dActive == dpu_reg::ctl::kCtlMerge3dActive && ctl_reg::kDscActive == dpu_reg::ctl::kCtlDscActive &&
              ctl_reg::kWbActive == dpu_reg::ctl::kCtlWbActive && ctl_reg::kCwbActive == dpu_reg::ctl::kCtlCwbActive &&
              ctl_reg::kIntfActive == dpu_reg::ctl::kCtlIntfActive && ctl_reg::kCdmActive == dpu_reg::ctl::kCtlCdmActive &&
              ctl_reg::kFetchPipeActive == dpu_reg::ctl::kCtlFetchPipeActive);
static_assert(ctl_reg::kMerge3dFlush == dpu_reg::ctl::kCtlMerge3dFlush && ctl_reg::kDscFlush == dpu_reg::ctl::kCtlDscFlush &&
              ctl_reg::kWbFlush == dpu_reg::ctl::kCtlWbFlush && ctl_reg::kCwbFlush == dpu_reg::ctl::kCtlCwbFlush &&
              ctl_reg::kIntfFlush == dpu_reg::ctl::kCtlIntfFlush && ctl_reg::kCdmFlush == dpu_reg::ctl::kCtlCdmFlush &&
              ctl_reg::kPeriphFlush == dpu_reg::ctl::kCtlPeriphFlush);
static_assert(ctl_reg::kPipeActive == dpu_reg::ctl::kCtlPipeActive && ctl_reg::kLayerActive == dpu_reg::ctl::kCtlLayerActive &&
              ctl_reg::kIntfMaster == dpu_reg::ctl::kCtlIntfMaster);
static_assert(ctl_reg::kBorderColourOut == dpu_reg::ctl::kCtlMixerBorderOut && kFlushCtl == dpu_reg::ctl::kCtlFlushMaskCtl);
static_assert(ctl_reg::kSwResetTimeoutUs == dpu_reg::ctl::kDpuRegResetTimeoutUs && ctl_reg::kTopDefaultGroup == dpu_reg::ctl::kCtlDefaultGroupId << 28);
static_assert(kFlushMerge3d == 1u << dpu_reg::ctl::kMerge3dIdx && kFlushDsc == 1u << dpu_reg::ctl::kDscIdx && kFlushCdm == 1u << dpu_reg::ctl::kCdmIdx &&
              kFlushPeriph == 1u << dpu_reg::ctl::kPeriphIdx && kFlushIntf == 1u << dpu_reg::ctl::kIntfIdx && kFlushWb == 1u << dpu_reg::ctl::kWbIdx &&
              kFlushCwb == 1u << dpu_reg::ctl::kCwbIdx && kFlushDsppGroup == 1u << dpu_reg::ctl::kDsppIdx);

namespace {

// CTL_FLUSH bit + 1 per SSPP id (0 = none), the common layout; DMA4/5 exist from DPU 7, CURSOR0/1 only before DPU 5.
constexpr uint8_t kSsppFlushBit[kSsppIdCount] = {
    1, 2, 3, 19,       // VIG0..3: bits 0, 1, 2, 18
    4, 5, 6, 20,       // RGB0..3: bits 3, 4, 5, 19
    12, 13, 25, 26,    // DMA0..3: bits 11, 12, 24, 25
    14, 15,            // DMA4, DMA5: bits 13, 14 (DPU >= 7)
    23, 24,            // CURSOR0, CURSOR1: bits 22, 23 (before DPU 5)
};
constexpr uint8_t kMixerFlushBit[8] = {6, 7, 8, 9, 10, 20, 21, 27};

// 5.4.2: where each pipe rectangle's stage goes. `ext_shift` only for word 0; word 0xff = no such rectangle.
struct StageSlot {
  uint8_t word, shift, ext_shift;
};
constexpr uint8_t kNoWord = 0xff;
constexpr StageSlot kStageSlots[kSsppIdCount][2] = {
    {{0, 0, 0}, {3, 0, 0}},           // VIG0
    {{0, 3, 2}, {3, 4, 0}},           // VIG1
    {{0, 6, 4}, {3, 8, 0}},           // VIG2
    {{0, 26, 6}, {3, 12, 0}},         // VIG3
    {{0, 9, 8}, {kNoWord, 0, 0}},     // RGB0
    {{0, 12, 10}, {kNoWord, 0, 0}},   // RGB1
    {{0, 15, 12}, {kNoWord, 0, 0}},   // RGB2
    {{0, 29, 14}, {kNoWord, 0, 0}},   // RGB3
    {{0, 18, 16}, {2, 8, 0}},         // DMA0
    {{0, 21, 18}, {2, 12, 0}},        // DMA1
    {{2, 0, 0}, {2, 16, 0}},          // DMA2
    {{2, 4, 0}, {2, 20, 0}},          // DMA3
    {{4, 0, 0}, {4, 8, 0}},           // DMA4
    {{4, 4, 0}, {4, 12, 0}},          // DMA5
    {{1, 20, 0}, {kNoWord, 0, 0}},    // CURSOR0
    {{1, 26, 0}, {kNoWord, 0, 0}},    // CURSOR1
};

constexpr uint32_t sspp_index(SsppId pipe) { return static_cast<uint32_t>(pipe); }

// FETCH_PIPE_ACTIVE / PIPE_ACTIVE bit + 1 (DMA0..5 bits 0..5, VIG0..3 bits 16..19; RGB and cursor pipes have none).
constexpr uint8_t kFetchBit[kSsppIdCount] = {17, 18, 19, 20, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 0, 0};

}  // namespace

uint32_t flush_bit_sspp(uint8_t dpu_major, SsppId pipe) {
  const uint32_t index = sspp_index(pipe);
  if (index >= kSsppIdCount) [[unlikely]] return 0;
  if ((pipe == SsppId::Dma4 || pipe == SsppId::Dma5) && dpu_major < 7) return 0;
  if ((pipe == SsppId::Cursor0 || pipe == SsppId::Cursor1) && dpu_major >= 5) return 0;
  const uint32_t bit = kSsppFlushBit[index];
  return bit ? 1u << (bit - 1) : 0;
}

uint32_t flush_bit_mixer(uint8_t lm) { return lm < 8 ? 1u << kMixerFlushBit[lm] : 0; }

uint32_t flush_bit_dspp(uint8_t dpu_major, uint8_t dspp) {
  if (dpu_major >= 7) return dspp < 8 ? kFlushDsppGroup : 0;   // qualified by DSPP_n_FLUSH
  constexpr uint8_t kBits[4] = {13, 14, 15, 21};
  return dspp < 4 ? 1u << kBits[dspp] : 0;
}

uint32_t flush_bit_intf_legacy(uint8_t intf) { return intf < 4 ? 1u << (31 - intf) : 0; }

CtlError encode_blend_stages(const Catalog& catalog, ArrayView<const StagedPipe> pipes, LayerWords* out) {
  *out = LayerWords{};
  out->word[0] = ctl_reg::kBorderColourOut;
  const uint32_t max_stage = catalog.caps->max_mixer_blendstages < 14 ? catalog.caps->max_mixer_blendstages : 14;
  for (const StagedPipe& staged : pipes) {
    const SsppConfig* pipe = catalog.find_sspp(staged.pipe);
    if (pipe == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
    if (staged.rect > 1) [[unlikely]] return CtlError::BadRect;
    const bool multirect = (pipe->features & feature::kSsppSmartDmaV2) != 0 || pipe->rec0_rec1;
    if (staged.rect == 1 && !multirect) [[unlikely]] return CtlError::BadRect;
    const StageSlot slot = kStageSlots[sspp_index(staged.pipe)][staged.rect];
    if (slot.word == kNoWord) [[unlikely]] return CtlError::BadRect;
    if (slot.word == 4 && !catalog.layer_ext4()) [[unlikely]] return CtlError::Unsupported;
    if (staged.stage > max_stage) [[unlikely]] return CtlError::BadStage;
    const uint32_t value = uint32_t{staged.stage} + 1;
    if (slot.word == 0) {
      out->word[0] |= (value & 7) << slot.shift;
      out->word[1] |= uint32_t{value > 7} << slot.ext_shift;   // the overflow bit, stage >= 7
    } else {
      out->word[slot.word] |= (value & 0xf) << slot.shift;
    }
  }
  return CtlError::None;
}

CtlError encode_ctl_top(const Catalog& catalog, const CtlPathConfig& path, uint32_t* out) {
  *out = 0;
  if (path.intf != kNoBlock && catalog.find_intf(path.intf) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  if (path.wb != kNoBlock && catalog.find_wb(path.wb) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  if (catalog.ctl_v1()) {
    *out = (catalog.ctl_group_id() ? ctl_reg::kTopDefaultGroup : 0) | (path.command_mode ? ctl_reg::kTopCommandMode : 0);
    return CtlError::None;
  }
  uint32_t value = 0;
  if (path.intf != kNoBlock) value |= field(path.intf, 4, 4);
  if (path.mode_3d != 0) value |= (1u << 19) | field(uint32_t{path.mode_3d} - 1, 20, 2);
  if (path.wb != kNoBlock) value |= field((uint32_t{path.wb} & 3) + 2, 0, 4);
  if (path.command_mode) value |= ctl_reg::kTopCommandMode;
  value |= field(path.stream & 3u, 15, 2);
  *out = value;
  return CtlError::None;
}

CtlError Ctl::set_blend_stages(uint8_t lm, ArrayView<const StagedPipe> pipes) {
  if (catalog_.lm_source_select()) [[unlikely]] return CtlError::Unsupported;   // DPU >= 12 stages in the LM
  if (catalog_.find_lm(lm) == nullptr || lm > 5) [[unlikely]] return CtlError::NoSuchBlock;
  LayerWords words;
  const CtlError error = encode_blend_stages(catalog_, pipes, &words);
  if (error != CtlError::None) [[unlikely]] return error;
  mdp_.write32(reg(ctl_reg::layer(lm)), words.word[0]);
  mdp_.write32(reg(ctl_reg::layer_ext(lm)), words.word[1]);
  mdp_.write32(reg(ctl_reg::layer_ext2(lm)), words.word[2]);
  mdp_.write32(reg(ctl_reg::layer_ext3(lm)), words.word[3]);
  if (catalog_.layer_ext4()) mdp_.write32(reg(ctl_reg::layer_ext4(lm)), words.word[4]);
  return CtlError::None;
}

CtlError Ctl::clear_all_blend_stages() {
  if (catalog_.lm_source_select()) [[unlikely]] return CtlError::Unsupported;
  for (const LmConfig& lm : catalog_.lm) {
    const CtlError error = set_blend_stages(lm.id, ArrayView<const StagedPipe>());
    if (error != CtlError::None) [[unlikely]] return error;
  }
  return CtlError::None;
}

CtlError Ctl::set_fetch_pipes(ArrayView<const SsppId> pipes) {
  if (!catalog_.fetch_pipe_active()) [[unlikely]] return CtlError::Unsupported;
  uint32_t mask = 0;
  for (SsppId pipe : pipes) {
    if (catalog_.find_sspp(pipe) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
    const uint32_t bit = kFetchBit[sspp_index(pipe)];
    if (bit == 0) [[unlikely]] return CtlError::NoSuchBlock;
    mask |= 1u << (bit - 1);
  }
  mdp_.write32(reg(ctl_reg::kFetchPipeActive), mask);
  if (catalog_.lm_source_select()) mdp_.write32(reg(ctl_reg::kPipeActive), mask);
  return CtlError::None;
}

CtlError Ctl::set_active_mixers(ArrayView<const uint8_t> mixers) {
  if (!catalog_.lm_source_select()) [[unlikely]] return CtlError::Unsupported;
  uint32_t mask = 0;
  for (uint8_t lm : mixers) {
    if (catalog_.find_lm(lm) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
    mask |= 1u << lm;
  }
  mdp_.write32(reg(ctl_reg::kLayerActive), mask);
  return CtlError::None;
}

CtlError Ctl::setup_path(const CtlPathConfig& path) {
  uint32_t top;
  const CtlError error = encode_ctl_top(catalog_, path, &top);
  if (error != CtlError::None) [[unlikely]] return error;
  if (catalog_.ctl_v1()) {
    if (path.merge_3d != kNoBlock && catalog_.find_merge_3d(path.merge_3d) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  }
  mdp_.write32(reg(ctl_reg::kTop), top);
  if (!catalog_.ctl_v1()) return CtlError::None;
  if (path.intf != kNoBlock) {
    mdp_.set_bits32(reg(ctl_reg::kIntfActive), 1u << path.intf);
    if (path.intf_master) mdp_.write32(reg(ctl_reg::kIntfMaster), 1u << path.intf);
  }
  if (path.wb != kNoBlock) mdp_.set_bits32(reg(ctl_reg::kWbActive), 1u << path.wb);
  if (path.cwb_mask != 0) mdp_.set_bits32(reg(ctl_reg::kCwbActive), path.cwb_mask);
  if (path.dsc_mask != 0) mdp_.set_bits32(reg(ctl_reg::kDscActive), path.dsc_mask);
  if (path.merge_3d != kNoBlock) mdp_.set_bits32(reg(ctl_reg::kMerge3dActive), 1u << path.merge_3d);
  if (path.cdm) mdp_.write32(reg(ctl_reg::kCdmActive), 1);
  return CtlError::None;
}

CtlError Ctl::reset_path(const CtlPathConfig& path) {
  if (!catalog_.ctl_v1()) {
    mdp_.write32(reg(ctl_reg::kTop), 0);
    return CtlError::None;
  }
  if (path.intf != kNoBlock) {
    if (catalog_.find_intf(path.intf) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
    mdp_.clear_bits32(reg(ctl_reg::kIntfActive), 1u << path.intf);
    if ((mdp_.read32(reg(ctl_reg::kIntfMaster)) >> path.intf) & 1) mdp_.write32(reg(ctl_reg::kIntfMaster), 0);
  }
  if (path.wb != kNoBlock) mdp_.clear_bits32(reg(ctl_reg::kWbActive), 1u << path.wb);
  if (path.cwb_mask != 0) mdp_.clear_bits32(reg(ctl_reg::kCwbActive), path.cwb_mask);
  if (path.dsc_mask != 0) mdp_.clear_bits32(reg(ctl_reg::kDscActive), path.dsc_mask);
  if (path.merge_3d != kNoBlock) mdp_.clear_bits32(reg(ctl_reg::kMerge3dActive), 1u << path.merge_3d);
  if (path.cdm) mdp_.write32(reg(ctl_reg::kCdmActive), 0);
  return CtlError::None;
}

CtlError Ctl::flush_sspp(SsppId pipe) {
  if (catalog_.find_sspp(pipe) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  const uint32_t bit = flush_bit_sspp(catalog_.major, pipe);
  if (bit == 0) [[unlikely]] return CtlError::Unsupported;
  pending_.flush |= bit;
  return CtlError::None;
}

CtlError Ctl::flush_mixer(uint8_t lm) {
  if (catalog_.find_lm(lm) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= flush_bit_mixer(lm) | kFlushCtl;
  return CtlError::None;
}

CtlError Ctl::flush_dspp(uint8_t dspp, uint32_t sub_blocks) {
  if (catalog_.find_dspp(dspp) == nullptr || dspp >= 8) [[unlikely]] return CtlError::NoSuchBlock;
  const uint32_t bit = flush_bit_dspp(catalog_.major, dspp);
  if (bit == 0) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= bit;
  if (catalog_.dspp_sub_flush()) pending_.dspp[dspp] |= sub_blocks & (ctl_reg::kDsppFlushPcc | ctl_reg::kDsppFlushGc);
  return CtlError::None;
}

CtlError Ctl::flush_intf(uint8_t intf) {
  if (catalog_.find_intf(intf) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  if (catalog_.ctl_v1()) {
    pending_.flush |= kFlushIntf;
    pending_.intf |= 1u << intf;
    return CtlError::None;
  }
  const uint32_t bit = flush_bit_intf_legacy(intf);
  if (bit == 0) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= bit;
  return CtlError::None;
}

CtlError Ctl::flush_wb(uint8_t wb) {
  if (catalog_.find_wb(wb) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= kFlushWb;
  if (catalog_.ctl_v1()) pending_.wb |= 1u << wb;
  return CtlError::None;
}

CtlError Ctl::flush_merge_3d(uint8_t merge_3d) {
  if (!catalog_.ctl_v1()) [[unlikely]] return CtlError::Unsupported;
  if (catalog_.find_merge_3d(merge_3d) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= kFlushMerge3d;
  pending_.merge_3d |= 1u << merge_3d;
  return CtlError::None;
}

CtlError Ctl::flush_dsc(uint8_t dsc) {
  if (!catalog_.ctl_v1()) [[unlikely]] return CtlError::Unsupported;
  if (catalog_.find_dsc(dsc) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= kFlushDsc;
  pending_.dsc |= 1u << dsc;
  return CtlError::None;
}

CtlError Ctl::flush_cwb(uint8_t cwb) {
  if (!catalog_.ctl_v1()) [[unlikely]] return CtlError::Unsupported;
  if (catalog_.find_cwb(cwb) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= kFlushCwb;
  pending_.cwb |= 1u << cwb;
  return CtlError::None;
}

CtlError Ctl::flush_cdm() {
  if (catalog_.cdm.len == 0) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= kFlushCdm;
  if (catalog_.ctl_v1()) pending_.cdm = 1;   // CDM_0, the only instance
  return CtlError::None;
}

CtlError Ctl::flush_periph(uint8_t intf) {
  if (!catalog_.ctl_v1()) [[unlikely]] return CtlError::Unsupported;
  if (catalog_.find_intf(intf) == nullptr) [[unlikely]] return CtlError::NoSuchBlock;
  pending_.flush |= kFlushPeriph;
  pending_.periph |= 1u << intf;
  return CtlError::None;
}

void Ctl::trigger_flush() {
  if (catalog_.ctl_v1()) {
    const uint32_t flush = pending_.flush;
    if (flush & kFlushMerge3d) mdp_.write32(reg(ctl_reg::kMerge3dFlush), pending_.merge_3d);
    if (flush & kFlushIntf) mdp_.write32(reg(ctl_reg::kIntfFlush), pending_.intf);
    if (flush & kFlushWb) mdp_.write32(reg(ctl_reg::kWbFlush), pending_.wb);
    if (flush & kFlushCwb) mdp_.write32(reg(ctl_reg::kCwbFlush), pending_.cwb);
    if (flush & kFlushDsc) mdp_.write32(reg(ctl_reg::kDscFlush), pending_.dsc);
    if (flush & kFlushCdm) mdp_.write32(reg(ctl_reg::kCdmFlush), pending_.cdm);
    if (flush & kFlushPeriph) mdp_.write32(reg(ctl_reg::kPeriphFlush), pending_.periph);
    if ((flush & kFlushDsppGroup) && catalog_.dspp_sub_flush()) {
      for (uint32_t n = 0; n < 8; ++n) {
        if (pending_.dspp[n] != 0) mdp_.write32(reg(ctl_reg::dspp_flush(n)), pending_.dspp[n]);
      }
    }
    io_store_barrier();
  }
  mdp_.write32(reg(ctl_reg::kFlush), pending_.flush);
  clear_pending();
}

CtlError Ctl::reset(driver::ITimeSource& time) {
  mdp_.write32(reg(ctl_reg::kSwReset), 1);
  if (!mdp_.poll32(reg(ctl_reg::kSwReset), 1, 0, time, ctl_reg::kSwResetTimeoutUs, 20)) [[unlikely]] return CtlError::Timeout;
  return CtlError::None;
}

}  // namespace hardware::qcom_display
