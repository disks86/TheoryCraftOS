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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5Scanout.hpp"

namespace hardware::qcom_display {

namespace r = mdp_reg::mdp5;
namespace pipes = mdp_reg::mdp5_pipe;
namespace intf_types = mdp_reg::mdp5_intf_type;

namespace {

constexpr uint32_t kSizeMax = 0xffff;   // the 16-bit WIDTH / HEIGHT fields of SRC_SIZE, OUT_SIZE and LM_OUT_SIZE, and STRIDE P0
constexpr uint64_t kAddressLimit = uint64_t{1} << 32;
// The pipes in the order the path tries them: RGB pipes fetch RGB without a CSC to set up; DMA pipes next; VIG pipes last.
constexpr uint8_t kPipeOrder[] = {pipes::kSsppRgb0, pipes::kSsppRgb1, pipes::kSsppRgb2, pipes::kSsppRgb3, pipes::kSsppDma0,
                                  pipes::kSsppDma1, pipes::kSsppVig0, pipes::kSsppVig1, pipes::kSsppVig2, pipes::kSsppVig3};
constexpr Mdp5SmpPlane kXrgbPlane{4, 1};

uint32_t size_word(uint32_t width, uint32_t height) { return height << 16 | width; }

const PixelFormat* scanout_format() { return find_format(FormatId::Xrgb8888, false); }

}  // namespace

bool mdp5_src_format(const PixelFormat& format, uint32_t* out) {
  *out = 0;
  if (format.mode != FetchMode::Linear || format.dx() || format.bytes_per_pixel == 0 || format.bytes_per_pixel > 4 ||
      format.unpack_count == 0 || format.unpack_count > 4) [[unlikely]] {
    return false;
  }
  uint32_t value = field(format.bpc_g, r::kPipeSrcFormatGBpcShift, 2) | field(format.bpc_b, r::kPipeSrcFormatBBpcShift, 2) |
                   field(format.bpc_r, r::kPipeSrcFormatRBpcShift, 2) | field(format.bpc_a, r::kPipeSrcFormatABpcShift, 2) |
                   field(format.bytes_per_pixel - 1u, r::kPipeSrcFormatCppShift, 2) |
                   field(format.unpack_count - 1u, r::kPipeSrcFormatUnpackCountShift, 2) |
                   field(static_cast<uint32_t>(format.fetch), r::kPipeSrcFormatFetchTypeShift, 2) |
                   field(static_cast<uint32_t>(format.chroma), r::kPipeSrcFormatChromaSampShift, 2);
  // Alpha is fetched only for interleaved formats that carry it (5.6: SRCC3_EN).
  if (format.alpha && format.fetch == FetchType::Interleaved) value |= r::kPipeSrcFormatAlphaEnable;
  if ((format.flags & kFormatUnpackTight) != 0) value |= r::kPipeSrcFormatUnpackTight;
  if ((format.flags & kFormatUnpackAlignMsb) != 0) value |= r::kPipeSrcFormatUnpackAlignMsb;
  *out = value;
  return true;
}

// --- Mdp5Pipe ------------------------------------------------------------------------------------------------------------------------

Mdp5Error Mdp5Pipe::program(const PixelFormat& format, const Mdp5PipePlane& plane) {
  if (!present()) [[unlikely]] return Mdp5Error::NotPresent;
  uint32_t src_format = 0;
  if (format.yuv() || format.planes != 1 || !mdp5_src_format(format, &src_format)) [[unlikely]] return Mdp5Error::BadArgument;
  const uint32_t w = plane.width, h = plane.height;
  if (w == 0 || h == 0 || w > kSizeMax || h > kSizeMax) [[unlikely]] return Mdp5Error::BadArgument;
  const uint64_t row = uint64_t{w} * format.bytes_per_pixel;
  if (plane.pitch < row || plane.pitch > kSizeMax) [[unlikely]] return Mdp5Error::BadArgument;
  // The last byte fetched must lie below 4 GiB (SRC0_ADDR is 32 bits).
  if (plane.address >= kAddressLimit || kAddressLimit - plane.address < uint64_t{plane.pitch} * (h - 1) + row) [[unlikely]] {
    return Mdp5Error::BadArgument;
  }
  const uint32_t size = size_word(w, h);
  mdp_.write32(reg(r::kPipeSrcImgSize), size);
  mdp_.write32(reg(r::kPipeSrcSize), size);
  mdp_.write32(reg(r::kPipeSrcXy), 0);
  mdp_.write32(reg(r::kPipeOutSize), size);
  mdp_.write32(reg(r::kPipeOutXy), 0);
  mdp_.write32(reg(r::kPipeSrc0Addr), static_cast<uint32_t>(plane.address));
  mdp_.write32(reg(r::kPipeSrc1Addr), 0);
  mdp_.write32(reg(r::kPipeSrc2Addr), 0);
  mdp_.write32(reg(r::kPipeSrc3Addr), 0);
  mdp_.write32(reg(r::kPipeSrcStrideA), plane.pitch);
  mdp_.write32(reg(r::kPipeSrcStrideB), 0);
  mdp_.write32(reg(r::kPipeSrcFormat), src_format);
  mdp_.write32(reg(r::kPipeSrcUnpack), encode_unpack_pattern(format));
  const uint32_t caps = config_.pipe_caps(pipe_);
  // SRC_OP_MODE: lossless BWC off, no flips; the software pixel extension override on pipes that have it, with zero extension and the
  // source size requested for every component group (5.6.3).
  uint32_t op = 0;
  if ((caps & mdp5_caps::kMdp5PipeSwPixExt) != 0) {
    op |= r::kPipeSrcOpModeSwPixExtOverride;
    for (const uint32_t group : r::kPipeSwPixExtInstances) {
      const uint32_t delta = group - r::kPipeSwPixExtInstances[0];
      mdp_.write32(reg(r::kPipeSwPixExtLr + delta), 0);
      mdp_.write32(reg(r::kPipeSwPixExtTb + delta), 0);
      mdp_.write32(reg(r::kPipeSwPixExtReqPixels + delta), size);
    }
  }
  mdp_.write32(reg(r::kPipeSrcOpMode), op);
  if ((caps & mdp5_caps::kMdp5PipeDecimation) != 0) mdp_.write32(reg(r::kPipeDecimation), 0);
  if ((caps & mdp5_caps::kMdp5PipeScale) != 0) {
    // The scaler off; the steps are unity ((src << 21) / dst with src = dst, 5.16) and the initial phases 0.
    uint32_t step_x = 0, step_y = 0;
    if (mdp5_phase_step(w, w, &step_x) != Mdp5Error::None || mdp5_phase_step(h, h, &step_y) != Mdp5Error::None) [[unlikely]] {
      return Mdp5Error::BadArgument;
    }
    mdp_.write32(reg(r::kPipeScaleConfig), 0);
    mdp_.write32(reg(r::kPipeScalePhaseStepX), step_x);
    mdp_.write32(reg(r::kPipeScalePhaseStepY), step_y);
    mdp_.write32(reg(r::kPipeScaleCrPhaseStepX), step_x);
    mdp_.write32(reg(r::kPipeScaleCrPhaseStepY), step_y);
    mdp_.write32(reg(r::kPipeScaleInitPhaseX), 0);
    mdp_.write32(reg(r::kPipeScaleInitPhaseY), 0);
  }
  // VIG pipes: the CSC off (RGB in, RGB out).
  if ((caps & mdp5_caps::kMdp5PipeCsc) != 0) mdp_.write32(reg(r::kPipeOpMode), 0);
  return Mdp5Error::None;
}

Mdp5Error Mdp5Pipe::set_address(uint64_t address) {
  if (!present()) [[unlikely]] return Mdp5Error::NotPresent;
  if (address >= kAddressLimit) [[unlikely]] return Mdp5Error::BadArgument;
  mdp_.write32(reg(r::kPipeSrc0Addr), static_cast<uint32_t>(address));
  return Mdp5Error::None;
}

// --- the path -----------------------------------------------------------------------------------------------------------------------

Mdp5PathBlocks choose_mdp5_path(const Mdp5Config& config, IntfType type, uint8_t controller) {
  Mdp5PathBlocks blocks;
  uint32_t wanted = intf_types::kIntfDisabled;
  switch (type) {
    case IntfType::Hdmi: wanted = intf_types::kIntfHdmi, blocks.kind = Mdp5IntfKind::Hdmi; break;
    case IntfType::Dsi: wanted = intf_types::kIntfDsi, blocks.kind = Mdp5IntfKind::Dsi; break;
    case IntfType::Dp: wanted = intf_types::kIntfEdp, blocks.kind = Mdp5IntfKind::Edp; break;
    case IntfType::None: break;
  }
  blocks.intf_type = static_cast<uint8_t>(wanted);
  // The n-th DSI interface is DSI controller n; the other types have one interface.
  uint32_t skip = type == IntfType::Dsi ? controller : 0;
  const uint32_t intfs = config.intf.count < 4 ? config.intf.count : 4;   // DISP_INTF_SEL and the timing flush bits cover INTF0..3
  for (uint32_t n = 0; wanted != intf_types::kIntfDisabled && n < intfs && blocks.intf < 0; ++n) {
    if (config.intf.base[n] == 0 || config.intf.connect[n] != wanted) continue;
    if (skip == 0) blocks.intf = static_cast<int8_t>(n);
    else --skip;
  }
  for (const uint8_t pipe : kPipeOrder) {
    if (config.pipe_base(pipe) == 0 || (config.has_smp() && config.smp.clients[pipe] == 0)) continue;
    blocks.pipe = pipe;
    break;
  }
  for (uint32_t i = 0; i < config.lm.count; ++i) {
    if ((config.lm.instances[i].caps & mdp5_caps::kMdp5LmDisplay) == 0) continue;
    blocks.lm = static_cast<int8_t>(i);
    break;
  }
  return blocks;
}

bool Mdp5Scanout::mode_fits(const DisplayMode& mode, uint32_t pixel_khz) const {
  const Mdp5Config* config = core_.config();
  if (config == nullptr || pixel_khz == 0) [[unlikely]] return false;
  const uint32_t w = mode.hdisplay, h = mode.vdisplay;
  if (w == 0 || h == 0 || w > config->lm.max_width || h > config->lm.max_height || w > kSizeMax || h > kSizeMax) return false;
  if (uint64_t{w} * kXrgbPlane.cpp > kSizeMax) return false;   // the row must fit STRIDE P0
  Mdp5IntfTimingRegisters timing;
  if (mdp5_intf_timing(mode, Mdp5IntfKind::Hdmi, 8, &timing) != Mdp5Error::None) return false;
  const Mdp5PathBlocks blocks = choose_mdp5_path(*config, IntfType::Hdmi, 0);
  if (blocks.pipe == 0 || blocks.lm < 0) return false;
  Mdp5Smp* smp = core_.smp();
  if (smp == nullptr) return true;
  // Two lines of the plane in the pool: the free blocks, those this pipe holds now, and the client's reserved ones.
  const uint32_t client = config->smp.clients[blocks.pipe];
  const uint32_t available = static_cast<uint32_t>(__builtin_popcountll(smp->free_blocks()) +
                                                   __builtin_popcountll(smp->blocks_of_client(client))) +
                             config->smp.reserved[client];
  return smp->blocks_for(w, kXrgbPlane) <= available;
}

ScanoutError Mdp5Scanout::enable(const ScanoutRequest& request) {
  if (active_) disable();
  error_ = Mdp5Error::None;
  const Mdp5Config* config = core_.config();
  if (config == nullptr || !core_.running() || core_.suspended() || core_.interrupts() == nullptr) [[unlikely]] {
    return fail(ScanoutError::Block, Mdp5Error::NotRunning);
  }
  const DisplayMode& m = request.mode;
  const ScanoutSurface& s = request.surface;
  if (s.width != m.hdisplay || s.height != m.vdisplay || request.pixel_khz == 0) [[unlikely]] {
    return fail(ScanoutError::BadArgument, Mdp5Error::BadArgument);
  }
  blocks_ = choose_mdp5_path(*config, request.type, request.controller);
  if (blocks_.intf < 0) [[unlikely]] return fail(ScanoutError::NoIntf, Mdp5Error::NotPresent);
  if (blocks_.pipe == 0 || blocks_.lm < 0) [[unlikely]] return fail(ScanoutError::Resources, Mdp5Error::NotPresent);
  const uint32_t intf_index = static_cast<uint32_t>(blocks_.intf), lm = static_cast<uint32_t>(blocks_.lm);
  Mdp5IntfTimingRegisters timing;
  if (const Mdp5Error e = mdp5_intf_timing(m, blocks_.kind, panel_bpc_bits(request.panel.bpc_g), &timing); e != Mdp5Error::None) [[unlikely]] {
    return fail(ScanoutError::BadArgument, e);
  }
  const PixelFormat* format = scanout_format();
  if (format == nullptr) [[unlikely]] return fail(ScanoutError::BadArgument, Mdp5Error::NotPresent);
  const uint64_t frame_us = uint64_t{m.htotal} * m.vtotal * 1000 / request.pixel_khz;
  frame_us_ = frame_us == 0 ? 1 : frame_us > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(frame_us);

  // The SMP blocks for two lines of the plane (5.16).
  if (Mdp5Smp* smp = core_.smp()) {
    const uint32_t blocks = smp->blocks_for(s.width, kXrgbPlane);
    if (const Mdp5Error e = smp->assign(blocks_.pipe, ArrayView<const uint32_t>(&blocks, 1)); e != Mdp5Error::None) [[unlikely]] {
      return fail(ScanoutError::Resources, e);
    }
    smp_taken_ = true;
  }
  Mdp5Pipe pipe(mdp_, *config, blocks_.pipe);
  if (const Mdp5Error e = pipe.program(*format, Mdp5PipePlane{s.address, s.pitch, s.width, s.height}); e != Mdp5Error::None) [[unlikely]] {
    return fail(ScanoutError::BadArgument, e);
  }
  Mdp5Mixer mixer(mdp_, *config, lm);
  if (const Mdp5Error e = mixer.set_out_size(s.width, s.height); e != Mdp5Error::None) [[unlikely]] return fail(ScanoutError::BadArgument, e);
  mixer.set_border_color(0, 0);
  if (const Mdp5Error e = mixer.set_blend(ArrayView<const Mdp5StageBlend>(), false); e != Mdp5Error::None) [[unlikely]] {
    return fail(ScanoutError::Block, e);
  }
  Mdp5Ctl ctl(mdp_, *config, kCtl, time_);
  Mdp5CtlOpSetup op;
  op.intf = static_cast<int8_t>(intf_index);
  op.mode = Mdp5CtlMode::Video;
  if (const Mdp5Error e = ctl.set_op(op); e != Mdp5Error::None) [[unlikely]] return fail(ScanoutError::Block, e);
  const Mdp5StagedPipe staged{blocks_.pipe, static_cast<uint8_t>(mdp_reg::mdp_mixer_stage_id::kStageBase)};
  staged_ = true;   // CTL_OP is set: undo clears it with the staging
  if (const Mdp5Error e = ctl.stage(lm, ArrayView<const Mdp5StagedPipe>(&staged, 1)); e != Mdp5Error::None) [[unlikely]] {
    return fail(ScanoutError::Block, e);
  }
  staged_flush_ = pipe.flush_bit() | mixer.flush_bit();
  if (const Mdp5Error e = mdp5_set_intf_select(mdp_, *config, intf_index, blocks_.intf_type); e != Mdp5Error::None) [[unlikely]] {
    return fail(ScanoutError::Block, e);
  }
  selected_ = true;
  Mdp5Intf intf(mdp_, *config, intf_index, time_);
  if (const Mdp5Error e = intf.program(timing); e != Mdp5Error::None) [[unlikely]] return fail(ScanoutError::Block, e);
  const uint32_t underrun = mdp5_irq_intf_underrun(intf_index);
  __atomic_store_n(&underruns_, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&underrun_bit_, underrun, __ATOMIC_RELEASE);
  core_.interrupts()->enable(underrun);
  // One flush of everything programmed, then the timing engine (10.4: the MDP5 CTL flush model), and the commit completes when the
  // flushed bits read 0.
  const uint32_t written = ctl.flush(staged_flush_ | mdp5_timing_flush(intf_index));
  if (const Mdp5Error e = intf.enable(ctl); e != Mdp5Error::None) [[unlikely]] return fail(ScanoutError::Block, e);
  engine_on_ = true;
  if (const Mdp5Error e = ctl.wait_flush(written); e != Mdp5Error::None) [[unlikely]] return fail(ScanoutError::Commit, e);
  active_ = true;
  return ScanoutError::None;
}

ScanoutError Mdp5Scanout::flip(uint64_t address) {
  const Mdp5Config* config = core_.config();
  if (!active_ || config == nullptr) [[unlikely]] return ScanoutError::NotActive;
  Mdp5Pipe pipe(mdp_, *config, blocks_.pipe);
  if (const Mdp5Error e = pipe.set_address(address); e != Mdp5Error::None) [[unlikely]] {
    error_ = e;
    return ScanoutError::BadArgument;
  }
  Mdp5Ctl ctl(mdp_, *config, kCtl, time_);
  const uint32_t written = ctl.flush(pipe.flush_bit());
  if (const Mdp5Error e = ctl.wait_flush(written); e != Mdp5Error::None) [[unlikely]] {
    error_ = e;
    return ScanoutError::Commit;
  }
  return ScanoutError::None;
}

void Mdp5Scanout::disable() {
  if (!active_) return;
  undo();
}

void Mdp5Scanout::undo() {
  active_ = false;
  const Mdp5Config* config = core_.config();
  if (config == nullptr) [[unlikely]] {
    engine_on_ = staged_ = selected_ = smp_taken_ = false;
    return;
  }
  Mdp5Ctl ctl(mdp_, *config, kCtl, time_);
  if (engine_on_) {
    // TIMING_ENGINE_EN = 0, flush, one frame for the engine to stop (5.16 "Disable").
    (void)Mdp5Intf(mdp_, *config, static_cast<uint32_t>(blocks_.intf), time_).disable(ctl, frame_us_);
    engine_on_ = false;
  }
  if (const uint32_t bit = __atomic_load_n(&underrun_bit_, __ATOMIC_RELAXED); bit != 0) {
    __atomic_store_n(&underrun_bit_, 0, __ATOMIC_RELEASE);
    if (Mdp5Interrupts* irqs = core_.interrupts()) irqs->disable(bit);
  }
  if (staged_) {
    // The mixer back to its border colour, the CTL detached from the INTF.
    if (blocks_.lm >= 0) (void)ctl.stage(static_cast<uint32_t>(blocks_.lm), ArrayView<const Mdp5StagedPipe>());
    (void)ctl.flush(staged_flush_);
    mdp_.write32(ctl.base() + r::kCtlOp, 0);
    staged_ = false;
  }
  if (selected_) {
    (void)mdp5_set_intf_select(mdp_, *config, static_cast<uint32_t>(blocks_.intf), intf_types::kIntfDisabled);
    selected_ = false;
  }
  if (smp_taken_) {
    if (Mdp5Smp* smp = core_.smp()) smp->release(blocks_.pipe);
    smp_taken_ = false;
  }
  staged_flush_ = 0;
}

bool Mdp5Scanout::handle_interrupt() {
  Mdp5Interrupts* irqs = core_.interrupts();
  if (irqs == nullptr) [[unlikely]] return false;
  const uint32_t pending = irqs->handle();
  if ((pending & __atomic_load_n(&underrun_bit_, __ATOMIC_ACQUIRE)) != 0) __atomic_add_fetch(&underruns_, 1, __ATOMIC_RELAXED);
  return pending != 0;
}

}  // namespace hardware::qcom_display
