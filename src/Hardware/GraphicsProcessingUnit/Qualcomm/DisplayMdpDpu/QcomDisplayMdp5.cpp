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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5CatalogData.hpp"

namespace hardware::qcom_display {

using driver::PlatformReference;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;
namespace r = mdp_reg::mdp5;

// The PINGPONG tear-check registers of MDP5 are those of the DPU PINGPONG (5.10), so TearCheck serves both.
static_assert(r::kPpTearCheckEn == tear_reg::kEnable && r::kPpSyncConfigVsync == tear_reg::kSyncConfigVsync &&
              r::kPpSyncConfigHeight == tear_reg::kSyncConfigHeight && r::kPpSyncWrcount == tear_reg::kSyncWrcount &&
              r::kPpVsyncInitVal == tear_reg::kVsyncInitVal && r::kPpSyncThresh == tear_reg::kSyncThresh &&
              r::kPpStartPos == tear_reg::kStartPos && r::kPpRdPtrIrq == tear_reg::kRdPtrIrq &&
              r::kPpPpLineCount == tear_reg::kLineCount && r::kPpAutorefreshConfig == tear_reg::kAutorefreshConfig &&
              r::kPpSyncConfigVsyncInEn == tear_reg::kVsyncInEn && r::kPpSyncConfigVsyncCounterEn == tear_reg::kVsyncCounterEn);
// The MDP5 blend OP_MODE layout is the DPU BLENDn_OP layout of 12.3.
static_assert(r::kLmBlendOpModeFgInvAlpha == blend_op::kFgInv && r::kLmBlendOpModeFgModAlpha == blend_op::kFgMod &&
              r::kLmBlendOpModeFgInvModAlpha == blend_op::kFgInvMod && r::kLmBlendOpModeBgInvAlpha == blend_op::kBgInv &&
              r::kLmBlendOpModeBgModAlpha == blend_op::kBgMod && r::kLmBlendOpModeBgInvModAlpha == blend_op::kBgInvMod &&
              r::kLmBlendOpModeBgAlphaShift == 8 && r::kLmBlendOpModeFgAlphaShift == 0);

// --- configuration -----------------------------------------------------------------------------------------------------------------

namespace {

struct PipeSlot {
  uint8_t kind;    // 0 vig, 1 rgb, 2 dma, 3 cursor
  uint8_t index;
};
// mdp5_pipe -> the configuration's list (VIG0..2 = 1..3, RGB0..2 = 4..6, DMA0..1 = 7..8, VIG3 = 9, RGB3 = 10, CURSOR0..1 = 11..12).
constexpr PipeSlot kPipeSlots[kMdp5PipeSlots] = {{0xff, 0}, {0, 0}, {0, 1}, {0, 2}, {1, 0}, {1, 1}, {1, 2},
                                                 {2, 0},    {2, 1}, {0, 3}, {1, 3}, {3, 0}, {3, 1}};

const Mdp5PipeBlocks* pipe_blocks(const Mdp5Config& config, uint32_t pipe, uint32_t* index) {
  if (pipe == 0 || pipe >= kMdp5PipeSlots) [[unlikely]] return nullptr;
  const PipeSlot slot = kPipeSlots[pipe];
  const Mdp5PipeBlocks* blocks = slot.kind == 0 ? &config.pipe_vig : slot.kind == 1 ? &config.pipe_rgb
                                 : slot.kind == 2 ? &config.pipe_dma : &config.pipe_cursor;
  if (slot.index >= blocks->count) return nullptr;
  *index = slot.index;
  return blocks;
}

// CTL_FLUSH bit per mdp5_pipe (companion: VIG0 0, VIG1 1, VIG2 2, RGB0 3, RGB1 4, RGB2 5, DMA0 11, DMA1 12, VIG3 18, RGB3 19,
// CURSOR0 22, CURSOR1 23).
constexpr uint32_t kPipeFlush[kMdp5PipeSlots] = {0,
                                                 r::kCtlFlushVig0, r::kCtlFlushVig1, r::kCtlFlushVig2,
                                                 r::kCtlFlushRgb0, r::kCtlFlushRgb1, r::kCtlFlushRgb2,
                                                 r::kCtlFlushDma0, r::kCtlFlushDma1,
                                                 r::kCtlFlushVig3, r::kCtlFlushRgb3,
                                                 r::kCtlFlushCursor0, r::kCtlFlushCursor1};
constexpr uint32_t kLmFlush[6] = {r::kCtlFlushLm0, r::kCtlFlushLm1, r::kCtlFlushLm2, r::kCtlFlushLm3, r::kCtlFlushLm4, r::kCtlFlushLm5};
constexpr uint32_t kDsppFlush[4] = {r::kCtlFlushDspp0, r::kCtlFlushDspp1, r::kCtlFlushDspp2, r::kCtlFlushDspp3};
constexpr uint32_t kTimingFlush[4] = {r::kCtlFlushTiming0, r::kCtlFlushTiming1, r::kCtlFlushTiming2, r::kCtlFlushTiming3};

// LAYER field shift and LAYER_EXT bit 3 per non-cursor pipe (companion).
struct LayerField {
  uint8_t shift;
  uint32_t bit3;
};
constexpr LayerField kLayerFields[11] = {{0, 0},
                                         {r::kCtlLayerRegVig0Shift, r::kCtlLayerExtRegVig0Bit3},
                                         {r::kCtlLayerRegVig1Shift, r::kCtlLayerExtRegVig1Bit3},
                                         {r::kCtlLayerRegVig2Shift, r::kCtlLayerExtRegVig2Bit3},
                                         {r::kCtlLayerRegRgb0Shift, r::kCtlLayerExtRegRgb0Bit3},
                                         {r::kCtlLayerRegRgb1Shift, r::kCtlLayerExtRegRgb1Bit3},
                                         {r::kCtlLayerRegRgb2Shift, r::kCtlLayerExtRegRgb2Bit3},
                                         {r::kCtlLayerRegDma0Shift, r::kCtlLayerExtRegDma0Bit3},
                                         {r::kCtlLayerRegDma1Shift, r::kCtlLayerExtRegDma1Bit3},
                                         {r::kCtlLayerRegVig3Shift, r::kCtlLayerExtRegVig3Bit3},
                                         {r::kCtlLayerRegRgb3Shift, r::kCtlLayerExtRegRgb3Bit3}};
constexpr uint32_t kCursor0 = mdp_reg::mdp5_pipe::kSsppCursor0, kCursor1 = mdp_reg::mdp5_pipe::kSsppCursor1;
constexpr uint32_t kStageBase = mdp_reg::mdp_mixer_stage_id::kStageBase, kStageMax = mdp_reg::mdp_mixer_stage_id::kStageMax;

}  // namespace

uint32_t Mdp5Config::pipe_base(uint32_t pipe) const {
  uint32_t index = 0;
  const Mdp5PipeBlocks* blocks = pipe_blocks(*this, pipe, &index);
  return blocks != nullptr ? blocks->base[index] : 0;
}

uint32_t Mdp5Config::pipe_caps(uint32_t pipe) const {
  uint32_t index = 0;
  const Mdp5PipeBlocks* blocks = pipe_blocks(*this, pipe, &index);
  return blocks != nullptr ? blocks->caps : 0;
}

const Mdp5Config* mdp5_config_for_minor(uint32_t minor) {
  for (const Mdp5Config* config : mdp5_data::kConfigs) {
    if (config->minor == minor) return config;
  }
  return nullptr;
}

uint32_t mdp5_config_count() { return static_cast<uint32_t>(sizeof(mdp5_data::kConfigs) / sizeof(mdp5_data::kConfigs[0])); }

const Mdp5Config* mdp5_config_at(uint32_t index) { return index < mdp5_config_count() ? mdp5_data::kConfigs[index] : nullptr; }

// --- flush bits, CTL_OP, staging, scaler ---------------------------------------------------------------------------------------------

uint32_t mdp5_pipe_flush(uint32_t pipe) { return pipe < kMdp5PipeSlots ? kPipeFlush[pipe] : 0; }
uint32_t mdp5_lm_flush(uint32_t lm_id) { return lm_id < 6 ? kLmFlush[lm_id] : 0; }
uint32_t mdp5_dspp_flush(uint32_t dspp) { return dspp < 4 ? kDsppFlush[dspp] : 0; }
uint32_t mdp5_timing_flush(uint32_t intf) { return intf < 4 ? kTimingFlush[intf] : 0; }

Mdp5Error mdp5_ctl_op(const Mdp5CtlOpSetup& setup, uint32_t* out) {
  *out = 0;
  if (setup.intf < -1 || setup.intf > 3) [[unlikely]] return Mdp5Error::BadArgument;
  const bool virtual_intf = setup.intf < 0;
  // Writeback runs on the virtual interface; a display mode needs a real one.
  if (virtual_intf != (setup.mode == Mdp5CtlMode::Writeback)) [[unlikely]] return Mdp5Error::BadArgument;
  if (setup.mode == Mdp5CtlMode::Writeback && setup.wb > 2) [[unlikely]] return Mdp5Error::BadArgument;
  uint32_t op = virtual_intf ? 0 : (static_cast<uint32_t>(setup.intf + 1) << r::kCtlOpIntfNumShift) & r::kCtlOpIntfNumMask;
  if (setup.mode == Mdp5CtlMode::Command) op |= r::kCtlOpCmdMode;
  if (setup.mode == Mdp5CtlMode::Writeback) op |= (mdp_reg::mdp5_ctl_mode::kModeWb0Line + setup.wb) << r::kCtlOpModeShift;
  if (setup.pair_right_mixer) op |= r::kCtlOpPack3dEnable | (1u << r::kCtlOpPack3dShift);
  *out = op;
  return Mdp5Error::None;
}

Mdp5Error mdp5_encode_layers(const Mdp5Config& config, ArrayView<const Mdp5StagedPipe> pipes, Mdp5LayerRegisters* out) {
  *out = {};
  uint32_t layer = 0, ext = 0, seen = 0;
  uint8_t per_stage[kStageMax + 1] = {};
  bool base_used = false;
  const uint32_t per_stage_limit = (config.caps & mdp5_caps::kMdp5CapSrcSplit) != 0 ? 2 : 1;
  for (const Mdp5StagedPipe& p : pipes) {
    if (p.stage < kStageBase || p.stage > kStageMax || uint32_t{p.stage} - kStageBase >= config.lm.nb_stages) [[unlikely]] {
      return Mdp5Error::BadArgument;
    }
    if (config.pipe_base(p.pipe) == 0) [[unlikely]] return Mdp5Error::NotPresent;
    if ((seen & (1u << p.pipe)) != 0 || ++per_stage[p.stage] > per_stage_limit) [[unlikely]] return Mdp5Error::BadArgument;
    seen |= 1u << p.pipe;
    base_used |= p.stage == kStageBase;
    if (p.pipe == kCursor0 || p.pipe == kCursor1) {
      const uint32_t shift = p.pipe == kCursor0 ? r::kCtlLayerExtRegCursor0Shift : r::kCtlLayerExtRegCursor1Shift;
      ext |= uint32_t{p.stage} << shift;
      layer |= r::kCtlLayerRegCursorOut;
      continue;
    }
    // The 3-bit field holds the stage id's low bits; bit 3 of the id (STAGE6 = 8) goes into LAYER_EXT.
    layer |= (uint32_t{p.stage} & 7u) << kLayerFields[p.pipe].shift;
    if ((p.stage & 8u) != 0) ext |= kLayerFields[p.pipe].bit3;
  }
  if (!base_used) layer |= r::kCtlLayerRegBorderColor;
  *out = {layer, ext};
  return Mdp5Error::None;
}

Mdp5Error mdp5_phase_step(uint32_t src, uint32_t dst, uint32_t* step) {
  *step = 0;
  // A ratio of 32 or more overflows the 26-bit field (5.16).
  if (dst == 0 || uint64_t{src} >= uint64_t{dst} * 32) [[unlikely]] return Mdp5Error::BadArgument;
  *step = static_cast<uint32_t>((uint64_t{src} << 21) / dst);
  return Mdp5Error::None;
}

// --- SMP ---------------------------------------------------------------------------------------------------------------------------

void Mdp5Smp::reset() {
  taken_ = config_.smp.reserved_state & pool_mask();
  for (uint64_t& owned : owned_) owned = 0;
}

uint32_t Mdp5Smp::blocks_for(uint32_t width, const Mdp5SmpPlane& plane) const {
  if (config_.smp.mmb_size == 0 || plane.hsub == 0) [[unlikely]] return 0;
  const uint64_t fetch = uint64_t{width} * plane.cpp / plane.hsub;
  return static_cast<uint32_t>((fetch * kLines + config_.smp.mmb_size - 1) / config_.smp.mmb_size);
}

void Mdp5Smp::write_client(uint32_t mmb, uint32_t client) {
  // Three MMBs per register, 8 bits each; the registers continue at stride 4 past the companion's 8 entries (44-MMB pools need 15).
  const uint32_t offset = config_.mdp_base + 4 * (mmb / 3);
  const uint32_t shift = 8 * (mmb % 3);
  mdp_.update32(offset + r::kSmpAllocWReg, 0xffu << shift, (client & 0xffu) << shift);
  mdp_.update32(offset + r::kSmpAllocRReg, 0xffu << shift, (client & 0xffu) << shift);
}

void Mdp5Smp::write_watermarks(uint32_t pipe, uint32_t blocks) {
  const uint32_t base = config_.pipe_base(pipe);
  const uint32_t unit = blocks * entries_per_block() / 4;
  mdp_.write32(base + r::kPipeReqprioFifoWm0, unit);
  mdp_.write32(base + r::kPipeReqprioFifoWm1, 2 * unit);
  mdp_.write32(base + r::kPipeReqprioFifoWm2, 3 * unit);
}

void Mdp5Smp::release(uint32_t pipe) {
  if (pipe >= kMdp5PipeSlots || config_.smp.clients[pipe] == 0 || config_.pipe_base(pipe) == 0) return;
  for (uint32_t plane = 0; plane < kMaxPlanes; ++plane) {
    const uint32_t client = config_.smp.clients[pipe] + plane;
    if (client >= kMdp5SmpClients) break;
    uint64_t blocks = owned_[client];
    while (blocks != 0) {
      const uint32_t mmb = static_cast<uint32_t>(__builtin_ctzll(blocks));
      blocks &= blocks - 1;
      write_client(mmb, 0);
    }
    taken_ &= ~owned_[client];
    owned_[client] = 0;
  }
  write_watermarks(pipe, 0);
}

Mdp5Error Mdp5Smp::assign(uint32_t pipe, ArrayView<const uint32_t> blocks_per_plane) {
  if (!config_.has_smp()) [[unlikely]] return Mdp5Error::NotPresent;
  if (pipe >= kMdp5PipeSlots || config_.smp.clients[pipe] == 0 || config_.pipe_base(pipe) == 0) [[unlikely]] return Mdp5Error::NotPresent;
  if (blocks_per_plane.size() == 0 || blocks_per_plane.size() > kMaxPlanes) [[unlikely]] return Mdp5Error::BadArgument;
  if (config_.smp.clients[pipe] + blocks_per_plane.size() > kMdp5SmpClients) [[unlikely]] return Mdp5Error::BadArgument;
  release(pipe);
  // Choose the blocks first, so that a pool that is too small leaves the registers untouched.
  uint64_t chosen[kMaxPlanes] = {};
  uint64_t free = free_blocks();
  uint32_t total = 0;
  for (uint32_t plane = 0; plane < blocks_per_plane.size(); ++plane) {
    const uint32_t client = config_.smp.clients[pipe] + plane;
    const uint32_t reserved = config_.smp.reserved[client];
    const uint32_t wanted = blocks_per_plane[plane];
    uint32_t need = wanted > reserved ? wanted - reserved : 0;   // the reserved blocks are the firmware's, already assigned
    if (need > static_cast<uint32_t>(__builtin_popcountll(free))) [[unlikely]] return Mdp5Error::NoSpace;
    while (need-- > 0) {
      const uint64_t lowest = free & (0 - free);
      chosen[plane] |= lowest;
      free &= ~lowest;
      ++total;
    }
  }
  for (uint32_t plane = 0; plane < blocks_per_plane.size(); ++plane) {
    const uint32_t client = config_.smp.clients[pipe] + plane;
    owned_[client] = chosen[plane];
    taken_ |= chosen[plane];
    uint64_t blocks = chosen[plane];
    while (blocks != 0) {
      const uint32_t mmb = static_cast<uint32_t>(__builtin_ctzll(blocks));
      blocks &= blocks - 1;
      write_client(mmb, client);
    }
  }
  write_watermarks(pipe, total);
  return Mdp5Error::None;
}

// --- CTL ---------------------------------------------------------------------------------------------------------------------------

Mdp5Error Mdp5Ctl::set_op(const Mdp5CtlOpSetup& setup) {
  if (!present()) [[unlikely]] return Mdp5Error::NotPresent;
  uint32_t op = 0;
  if (const Mdp5Error e = mdp5_ctl_op(setup, &op); e != Mdp5Error::None) [[unlikely]] return e;
  mdp_.write32(base() + r::kCtlOp, op);
  mode_ = setup.mode;
  return Mdp5Error::None;
}

Mdp5Error Mdp5Ctl::stage(uint32_t lm, ArrayView<const Mdp5StagedPipe> pipes) {
  if (!present() || lm >= config_.lm.count) [[unlikely]] return Mdp5Error::NotPresent;
  Mdp5LayerRegisters regs{};
  if (const Mdp5Error e = mdp5_encode_layers(config_, pipes, &regs); e != Mdp5Error::None) [[unlikely]] return e;
  const uint32_t id = static_cast<uint32_t>(config_.lm.instances[lm].id);
  mdp_.write32(base() + r::kCtlLayerInstances[id], regs.layer);
  mdp_.write32(base() + r::kCtlLayerExtInstances[id], regs.layer_ext);
  staged_lm_flush_ |= mdp5_lm_flush(id);
  blend_pending_ = true;
  return Mdp5Error::None;
}

uint32_t Mdp5Ctl::flush(uint32_t mask) {
  if (!present()) [[unlikely]] return 0;
  constexpr uint32_t kCursors = r::kCtlFlushCursor0 | r::kCtlFlushCursor1;
  const uint32_t missing_cursor = mask & kCursors & ~config_.ctl.flush_hw_mask;
  if (missing_cursor != 0) mask = (mask & ~missing_cursor) | staged_lm_flush_;   // the cursor is flushed with its mixer
  if (blend_pending_) {
    mask |= r::kCtlFlushCtl;
    blend_pending_ = false;
  }
  mask &= config_.ctl.flush_hw_mask;
  io_store_barrier();
  mdp_.write32(base() + r::kCtlFlush, mask);
  return mask;
}

Mdp5Error Mdp5Ctl::wait_flush(uint32_t mask) {
  if (!present()) [[unlikely]] return Mdp5Error::NotPresent;
  for (uint32_t waited = 0;; waited += kFlushPollUs) {
    if ((mdp_.read32(base() + r::kCtlFlush) & mask) == 0) return Mdp5Error::None;
    if (waited >= kFlushTimeoutUs) [[unlikely]] return Mdp5Error::Timeout;
    time_.delay_us(kFlushPollUs);
  }
}

Mdp5Error Mdp5Ctl::start(bool encoder_enabled) {
  if (!present()) [[unlikely]] return Mdp5Error::NotPresent;
  const bool allowed = mode_ == Mdp5CtlMode::Writeback || (mode_ == Mdp5CtlMode::Command && encoder_enabled);
  if (!allowed) [[unlikely]] return Mdp5Error::BadArgument;
  io_store_barrier();
  mdp_.write32(base() + r::kCtlStart, 1);
  return Mdp5Error::None;
}

Mdp5Error mdp5_set_intf_select(driver::IRegisterSpace& mdp, const Mdp5Config& config, uint32_t intf, uint32_t type) {
  if (intf > 3 || type > 0xff) [[unlikely]] return Mdp5Error::BadArgument;
  if (intf >= config.intf.count || config.intf.base[intf] == 0) [[unlikely]] return Mdp5Error::NotPresent;
  mdp.update32(config.mdp_base + r::kDispIntfSel, 0xffu << (8 * intf), type << (8 * intf));
  return Mdp5Error::None;
}

// --- LM ----------------------------------------------------------------------------------------------------------------------------

Mdp5Error Mdp5Mixer::set_out_size(uint32_t width, uint32_t height) {
  if (!present()) [[unlikely]] return Mdp5Error::NotPresent;
  if (width == 0 || height == 0 || width > config_.lm.max_width || height > config_.lm.max_height || width > 0xffff || height > 0xffff)
      [[unlikely]] {
    return Mdp5Error::BadArgument;
  }
  mdp_.write32(reg(r::kLmOutSize), (height << 16) | width);
  return Mdp5Error::None;
}

Mdp5Error Mdp5Mixer::set_blend(ArrayView<const Mdp5StageBlend> stages, bool right_of_pair) {
  if (!present()) [[unlikely]] return Mdp5Error::NotPresent;
  constexpr uint32_t kStage0 = mdp_reg::mdp_mixer_stage_id::kStage0;
  for (const Mdp5StageBlend& s : stages) {
    if (s.stage < kStage0 || s.stage > kStageMax || uint32_t{s.stage} - kStageBase >= config_.lm.nb_stages) [[unlikely]] {
      return Mdp5Error::BadArgument;
    }
  }
  uint32_t color_out = right_of_pair ? r::kLmBlendColorOutSplitLeftRight : 0;
  for (const Mdp5StageBlend& s : stages) {
    const uint32_t j = s.stage - kStage0;
    const uint32_t block = config_.lm.base[lm_] + r::kLmBlendInstances[j] - r::kLmBlendInstances[0];
    const BlendSetup b = compute_blend(s.alpha, s.mode, s.format_has_alpha);
    mdp_.write32(block + r::kLmBlendOpMode, b.op);
    mdp_.write32(block + r::kLmBlendFgAlpha, b.fg_alpha >> 8);
    mdp_.write32(block + r::kLmBlendBgAlpha, b.bg_alpha >> 8);
    if (s.mode != PixelBlendMode::None && s.format_has_alpha) color_out |= r::kLmBlendColorOutStage0FgAlpha << j;
  }
  mdp_.write32(reg(r::kLmBlendColorOut), color_out);
  return Mdp5Error::None;
}

void Mdp5Mixer::set_border_color(uint32_t color0, uint32_t color1) {
  if (!present()) [[unlikely]] return;
  mdp_.write32(reg(r::kLmBorderColor0), color0);
  mdp_.write32(reg(r::kLmBorderColor1), color1);
}

// --- INTF --------------------------------------------------------------------------------------------------------------------------

Mdp5Error mdp5_intf_timing(const DisplayMode& m, Mdp5IntfKind kind, uint32_t bpc, Mdp5IntfTimingRegisters* out) {
  *out = {};
  const bool order_ok = m.hdisplay > 0 && m.hdisplay <= m.hsync_start && m.hsync_start < m.hsync_end && m.hsync_end <= m.htotal &&
                        m.vdisplay > 0 && m.vdisplay <= m.vsync_start && m.vsync_start < m.vsync_end && m.vsync_end <= m.vtotal;
  if (!order_ok || m.htotal > 0xffff || m.vtotal > 0xffff) [[unlikely]] return Mdp5Error::BadArgument;
  uint32_t bpc_code;
  switch (bpc) {
    case 4: bpc_code = 0x00; break;
    case 5: bpc_code = 0x15; break;
    case 6: bpc_code = 0x2a; break;
    case 8: bpc_code = 0x3f; break;
    default: [[unlikely]] return Mdp5Error::BadArgument;
  }
  const uint32_t hsync_start_x = m.htotal - m.hsync_start;
  const uint32_t hsync_end_x = m.htotal - (m.hsync_start - m.hdisplay) - 1;
  const uint32_t vsync_period = m.vtotal * m.htotal;   // both below 2^16
  uint32_t display_v_start = (m.vtotal - m.vsync_start) * m.htotal;
  uint32_t display_v_end = vsync_period - (m.vsync_start - m.vdisplay) * m.htotal - 1;
  if (kind == Mdp5IntfKind::Edp) {
    display_v_start += m.htotal - m.hsync_start;
    display_v_end -= m.hsync_start - m.hdisplay;
  }
  out->hsync_ctl = (m.htotal << r::kIntfHsyncCtlPeriodShift) | (m.hsync_end - m.hsync_start);
  out->vsync_period = vsync_period;
  out->vsync_len = (m.vsync_end - m.vsync_start) * m.htotal;
  out->display_v_start = display_v_start;
  out->display_v_end = display_v_end;
  out->display_hctl = (hsync_end_x << r::kIntfDisplayHctlEndShift) | hsync_start_x;
  const bool dsi = kind == Mdp5IntfKind::Dsi;   // DSI: active-high syncs
  out->polarity_ctl = dsi ? 0 : ((m.hsync_negative ? r::kIntfPolarityCtlHsyncLow : 0) | (m.vsync_negative ? r::kIntfPolarityCtlVsyncLow : 0));
  out->panel_format = 0x2100u | bpc_code;
  return Mdp5Error::None;
}

Mdp5Error Mdp5Intf::program(const Mdp5IntfTimingRegisters& t) {
  if (!present()) [[unlikely]] return Mdp5Error::NotPresent;
  mdp_.write32(reg(r::kIntfHsyncCtl), t.hsync_ctl);
  mdp_.write32(reg(r::kIntfVsyncPeriodF0), t.vsync_period);
  mdp_.write32(reg(r::kIntfVsyncLenF0), t.vsync_len);
  mdp_.write32(reg(r::kIntfDisplayHctl), t.display_hctl);
  mdp_.write32(reg(r::kIntfDisplayVstartF0), t.display_v_start);
  mdp_.write32(reg(r::kIntfDisplayVendF0), t.display_v_end);
  mdp_.write32(reg(r::kIntfActiveHctl), 0);
  mdp_.write32(reg(r::kIntfActiveVstartF0), 0);
  mdp_.write32(reg(r::kIntfActiveVendF0), 0);
  mdp_.write32(reg(r::kIntfBorderColor), 0);
  mdp_.write32(reg(r::kIntfUnderflowColor), 0xff);
  mdp_.write32(reg(r::kIntfHsyncSkew), 0);
  mdp_.write32(reg(r::kIntfPolarityCtl), t.polarity_ctl);
  mdp_.write32(reg(r::kIntfPanelFormat), t.panel_format);
  mdp_.write32(reg(r::kIntfFrameLineCountEn), 3);
  return Mdp5Error::None;
}

Mdp5Error Mdp5Intf::enable(Mdp5Ctl& ctl) {
  if (!present() || intf_ > 3) [[unlikely]] return Mdp5Error::NotPresent;
  mdp_.write32(reg(r::kIntfTimingEngineEn), 1);
  (void)ctl.flush(mdp5_timing_flush(intf_));
  return Mdp5Error::None;
}

Mdp5Error Mdp5Intf::disable(Mdp5Ctl& ctl, uint32_t frame_us) {
  if (!present() || intf_ > 3) [[unlikely]] return Mdp5Error::NotPresent;
  mdp_.write32(reg(r::kIntfTimingEngineEn), 0);
  (void)ctl.flush(mdp5_timing_flush(intf_));
  time_.delay_us(frame_us != 0 ? frame_us : 1);   // the engine stops at the end of the frame it is in
  return Mdp5Error::None;
}

Mdp5Error mdp5_program_tear_check(driver::IRegisterSpace& mdp, const Mdp5Config& config, uint32_t pp, uint32_t vdisplay, uint32_t vtotal,
                                  uint32_t refresh_hz, uint32_t vsync_hz) {
  if (pp >= config.pp.count) [[unlikely]] return Mdp5Error::NotPresent;
  TearCheckConfig tc{};
  if (compute_tear_check(vdisplay, vtotal, refresh_hz, vsync_hz, &tc) != BlockError::None) [[unlikely]] return Mdp5Error::BadArgument;
  tc.hw_vsync = true;   // SYNC_CONFIG_VSYNC = COUNTER_EN | IN_EN | count
  mdp.write32(config.pp.base[pp] + r::kPpAutorefreshConfig, 0);
  TearCheck(mdp, config.pp.base[pp]).program(tc);
  return Mdp5Error::None;
}

// --- interrupts --------------------------------------------------------------------------------------------------------------------

uint32_t mdp5_irq_intf_vsync(uint32_t intf) { return intf < 4 ? mdp_reg::mdp5_irq::kIntf0Vsync << (2 * intf) : 0; }
uint32_t mdp5_irq_intf_underrun(uint32_t intf) { return intf < 4 ? mdp_reg::mdp5_irq::kIntf0UnderRun << (2 * intf) : 0; }
uint32_t mdp5_irq_pp_done(uint32_t pp) { return pp < 4 ? mdp_reg::mdp5_irq::kPingPong0Done << pp : 0; }
uint32_t mdp5_irq_pp_rd_ptr(uint32_t pp) { return pp < 4 ? mdp_reg::mdp5_irq::kPingPong0RdPtr << pp : 0; }
uint32_t mdp5_irq_wb_done(uint32_t wb) {
  constexpr uint32_t kBits[3] = {mdp_reg::mdp5_irq::kWb0Done, mdp_reg::mdp5_irq::kWb1Done, mdp_reg::mdp5_irq::kWb2Done};
  return wb < 3 ? kBits[wb] : 0;
}

void Mdp5Interrupts::reset() {
  mdp_.write32(base_ + r::kIntrClear, 0xffffffffu);
  mdp_.write32(base_ + r::kIntrEn, 0);
  enabled_ = 0;
}

void Mdp5Interrupts::enable(uint32_t bits) {
  mdp_.write32(base_ + r::kIntrClear, bits);   // no stale event fires at once
  enabled_ |= bits;
  mdp_.write32(base_ + r::kIntrEn, enabled_);
}

void Mdp5Interrupts::disable(uint32_t bits) {
  enabled_ &= ~bits;
  mdp_.write32(base_ + r::kIntrEn, enabled_);
  mdp_.write32(base_ + r::kIntrClear, bits);
}

uint32_t Mdp5Interrupts::handle() {
  // EN is read back rather than taken from enabled_, which only the thread side writes.
  const uint32_t pending = mdp_.read32(base_ + r::kIntrStatus) & mdp_.read32(base_ + r::kIntrEn);
  if (pending != 0) mdp_.write32(base_ + r::kIntrClear, pending);
  return pending;
}

// --- the bring-up of 7.3 -----------------------------------------------------------------------------------------------------------

Mdp5Error Mdp5Core::clocks_on() {
  clock_status_ = ResourceStatus::Ok;
  uint32_t n = 0;
  for (const PlatformReference& ref : device_.reference_view()) {
    if (ref.kind != PlatformReferenceKind::Clock) continue;
    if (n >= kMaxClocks) [[unlikely]] {
      clock_status_ = ResourceStatus::NotFound;
      return Mdp5Error::Clock;
    }
    const ResourceStatus status = resources_.clock_enable(device_, ref.name.view());
    if (status == ResourceStatus::Unsupported) {
      unsupported_ |= 1u << n;
    } else if (status != ResourceStatus::Ok) [[unlikely]] {
      clock_status_ = status;
      return Mdp5Error::Clock;
    } else {
      clocks_switched_[n] = 1;
    }
    ++n;
  }
  return Mdp5Error::None;
}

void Mdp5Core::clocks_off() {
  uint32_t count = 0;
  for (const PlatformReference& ref : device_.reference_view()) count += ref.kind == PlatformReferenceKind::Clock;
  if (count > kMaxClocks) count = kMaxClocks;
  for (uint32_t i = count; i-- > 0;) {
    if (clocks_switched_[i] == 0) continue;
    uint32_t n = 0;
    for (const PlatformReference& ref : device_.reference_view()) {
      if (ref.kind != PlatformReferenceKind::Clock) continue;
      if (n++ != i) continue;
      (void)resources_.clock_disable(device_, ref.name.view());
      break;
    }
    clocks_switched_[i] = 0;
  }
}

Mdp5Error Mdp5Core::fail(Mdp5Error error) {
  interrupts_.reset();
  smp_.reset();
  if (iommu_attached_ && platform_.detach_iommu != nullptr) platform_.detach_iommu(platform_.iommu_context);
  iommu_attached_ = false;
  clocks_off();
  running_ = suspended_ = false;
  return error;
}

Mdp5Error Mdp5Core::bring_up(const Mdp5Platform& platform) {
  if (running_) return Mdp5Error::None;
  platform_ = platform;
  unsupported_ = splash_stopped_ = 0;
  // Step 1: clocks, version, configuration.
  if (const Mdp5Error e = clocks_on(); e != Mdp5Error::None) [[unlikely]] return fail(e);
  version_ = mdp_.read32(r::kHwVersion);
  if (version_ == 0xffffffffu) [[unlikely]] return fail(Mdp5Error::DeviceGone);
  const uint32_t major = (version_ & r::kHwVersionMajorMask) >> r::kHwVersionMajorShift;
  const uint32_t minor = (version_ & r::kHwVersionMinorMask) >> r::kHwVersionMinorShift;
  config_ = major == 1 ? mdp5_config_for_minor(minor) : nullptr;
  if (config_ == nullptr) [[unlikely]] return fail(Mdp5Error::WrongVersion);
  if (device_.reference(PlatformReferenceKind::Clock, "core") != nullptr) {
    // The configuration's max_clk for `core`; a fixed clock is left at the firmware's rate.
    const ResourceStatus s = resources_.clock_set_rate(device_, "core", config_->max_clk);
    if (s != ResourceStatus::Ok && s != ResourceStatus::Unsupported) [[unlikely]] {
      clock_status_ = s;
      return fail(Mdp5Error::Clock);
    }
  }
  // Step 2: interrupts cleared and off.
  interrupts_.emplace(mdp_, *config_);
  interrupts_->reset();
  // Step 3: every CTL_OP and DISP_INTF_SEL to 0.
  for (uint32_t i = 0; i < config_->ctl.count; ++i) mdp_.write32(config_->ctl.base[i] + r::kCtlOp, 0);
  mdp_.write32(config_->mdp_base + r::kDispIntfSel, 0);
  // Step 4: stop every interface's timing engine (the splash), then one frame of 16 ms.
  for (uint32_t i = 0; i < config_->intf.count; ++i) {
    const uint32_t base = config_->intf.base[i];
    if (base == 0) continue;
    splash_stopped_ += (mdp_.read32(base + r::kIntfTimingEngineEn) & 1u) != 0;
    mdp_.write32(base + r::kIntfTimingEngineEn, 0);
    mdp_.write32(base + r::kIntfFrameLineCountEn, 3);
  }
  io_store_barrier();
  time_.delay_us(kSplashWaitUs);
  // Step 5: IOMMU, SMP.
  if (platform.attach_iommu != nullptr) {
    if (!platform.attach_iommu(platform.iommu_context)) [[unlikely]] return fail(Mdp5Error::Iommu);
    iommu_attached_ = true;
  }
  if (config_->has_smp()) smp_.emplace(mdp_, *config_);
  running_ = true;
  suspended_ = false;
  return Mdp5Error::None;
}

void Mdp5Core::shut_down() {
  if (!running_) return;
  if (!suspended_ && interrupts_.has_value()) interrupts_->reset();
  (void)fail(Mdp5Error::None);
}

void Mdp5Core::suspend() {
  if (!running_ || suspended_) return;
  if (interrupts_.has_value()) interrupts_->reset();
  clocks_off();
  suspended_ = true;
}

Mdp5Error Mdp5Core::resume() {
  if (!running_) [[unlikely]] return Mdp5Error::NotRunning;
  if (!suspended_) return Mdp5Error::None;
  if (const Mdp5Error e = clocks_on(); e != Mdp5Error::None) [[unlikely]] {
    clocks_off();
    return e;
  }
  interrupts_->reset();
  suspended_ = false;
  return Mdp5Error::None;
}

}  // namespace hardware::qcom_display
