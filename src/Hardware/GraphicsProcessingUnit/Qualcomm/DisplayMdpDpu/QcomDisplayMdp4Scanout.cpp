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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4Scanout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace r = mdp_reg::mdp4;
namespace irq = mdp_reg::mdp4_irq;

namespace {

constexpr uint32_t kSizeMax = 0xffff;   // the 16-bit WIDTH / HEIGHT fields and SRC_STRIDE_A P0
constexpr uint64_t kAddressLimit = uint64_t{1} << 32;
constexpr uint32_t kXrgbBytes = 4;

uint32_t size_word(uint32_t width, uint32_t height) { return height << 16 | width; }
uint32_t pipe_reg(Mdp4Pipe pipe, uint32_t offset) { return offset + static_cast<uint32_t>(pipe) * r::kPipeStride; }

// The checks of Mdp4Timing::program (syncs in order, totals within 16 bits), without writing.
bool timing_fits(const DisplayMode& m) {
  return m.hdisplay > 0 && m.hdisplay <= m.hsync_start && m.hsync_start < m.hsync_end && m.hsync_end <= m.htotal && m.vdisplay > 0 &&
         m.vdisplay <= m.vsync_start && m.vsync_start < m.vsync_end && m.vsync_end <= m.vtotal && m.htotal <= kSizeMax &&
         m.vtotal <= kSizeMax;
}

}  // namespace

bool mdp4_src_format(const PixelFormat& format, uint32_t* out) {
  *out = 0;
  if (format.mode != FetchMode::Linear || format.dx() || format.bytes_per_pixel == 0 || format.bytes_per_pixel > 4 ||
      format.unpack_count == 0 || format.unpack_count > 4) [[unlikely]] {
    return false;
  }
  uint32_t value = field(format.bpc_g, r::kPipeSrcFormatGBpcShift, 2) | field(format.bpc_b, r::kPipeSrcFormatBBpcShift, 2) |
                   field(format.bpc_r, r::kPipeSrcFormatRBpcShift, 2) | field(format.bpc_a, r::kPipeSrcFormatABpcShift, 2) |
                   field(format.bytes_per_pixel - 1u, r::kPipeSrcFormatCppShift, 2) |
                   field(format.unpack_count - 1u, r::kPipeSrcFormatUnpackCountShift, 2) |
                   field(static_cast<uint32_t>(format.fetch), r::kPipeSrcFormatFetchPlanesShift, 2) |
                   field(static_cast<uint32_t>(format.chroma), r::kPipeSrcFormatChromaSampShift, 2);
  if (format.alpha && format.fetch == FetchType::Interleaved) value |= r::kPipeSrcFormatAlphaEnable;
  if ((format.flags & kFormatUnpackTight) != 0) value |= r::kPipeSrcFormatUnpackTight;
  if ((format.flags & kFormatUnpackAlignMsb) != 0) value |= r::kPipeSrcFormatUnpackAlignMsb;
  *out = value;
  return true;
}

Mdp4Error mdp4_program_pipe(driver::IRegisterSpace& mdp, Mdp4Pipe pipe, const PixelFormat& format, const Mdp4PipePlane& plane) {
  if (static_cast<uint32_t>(pipe) >= r::kPipeCount) [[unlikely]] return Mdp4Error::BadArgument;
  uint32_t src_format = 0;
  if (format.yuv() || format.planes != 1 || !mdp4_src_format(format, &src_format)) [[unlikely]] return Mdp4Error::BadArgument;
  const uint32_t w = plane.width, h = plane.height;
  if (w == 0 || h == 0 || w > kSizeMax || h > kSizeMax) [[unlikely]] return Mdp4Error::BadArgument;
  const uint64_t row = uint64_t{w} * format.bytes_per_pixel;
  if (plane.pitch < row || plane.pitch > kSizeMax) [[unlikely]] return Mdp4Error::BadArgument;
  if (plane.address >= kAddressLimit || kAddressLimit - plane.address < uint64_t{plane.pitch} * (h - 1) + row) [[unlikely]] {
    return Mdp4Error::BadArgument;
  }
  const uint32_t size = size_word(w, h);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcSize), size);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcXy), 0);
  mdp.write32(pipe_reg(pipe, r::kPipeDstSize), size);
  mdp.write32(pipe_reg(pipe, r::kPipeDstXy), 0);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcp0Base), static_cast<uint32_t>(plane.address));
  mdp.write32(pipe_reg(pipe, r::kPipeSrcp1Base), 0);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcp2Base), 0);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcp3Base), 0);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcStrideA), plane.pitch);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcStrideB), 0);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcFormat), src_format);
  mdp.write32(pipe_reg(pipe, r::kPipeSrcUnpack), encode_unpack_pattern(format));
  mdp.write32(pipe_reg(pipe, r::kPipeOpMode), 0);   // no scaling, no CSC, no flips
  return Mdp4Error::None;
}

Mdp4PathBlocks choose_mdp4_path(IntfType type, uint8_t controller) {
  Mdp4PathBlocks blocks;
  if (type == IntfType::Hdmi) {
    blocks = Mdp4PathBlocks{true, Mdp4TimingKind::Dtv, Mdp4DmaId::E, 1, Mdp4Pipe::Rgb2, Mdp4Intf::LcdcDtv, irq::kExternalVsync,
                            irq::kExternalIntfUderrun};
  } else if (type == IntfType::Dsi && controller == 0) {
    blocks = Mdp4PathBlocks{true, Mdp4TimingKind::Dsi, Mdp4DmaId::P, 0, Mdp4Pipe::Rgb1, Mdp4Intf::DsiVideo, irq::kPrimaryVsync,
                            irq::kPrimaryIntfUderrun};
  }
  return blocks;
}

bool Mdp4Scanout::mode_fits(const DisplayMode& mode, uint32_t pixel_khz) const {
  if (pixel_khz == 0 || !timing_fits(mode)) return false;
  return mode.hdisplay <= kSizeMax && mode.vdisplay <= kSizeMax && uint64_t{mode.hdisplay} * kXrgbBytes <= kSizeMax;
}

bool Mdp4Scanout::wait_vsync(uint32_t seen) {
  for (uint32_t waited = 0;; waited += kVsyncPollUs) {
    if (!delivered_) (void)handle_interrupt();
    if (vsyncs() != seen) return true;
    if (waited >= kVsyncTimeoutUs) [[unlikely]] return false;
    time_.delay_us(kVsyncPollUs);
  }
}

ScanoutError Mdp4Scanout::enable(const ScanoutRequest& request) {
  if (active_) disable();
  error_ = Mdp4Error::None;
  if (!core_.running() || core_.suspended() || core_.interrupts() == nullptr) [[unlikely]] {
    return fail(ScanoutError::Block, Mdp4Error::NotRunning);
  }
  const DisplayMode& m = request.mode;
  const ScanoutSurface& s = request.surface;
  if (s.width != m.hdisplay || s.height != m.vdisplay || request.pixel_khz == 0) [[unlikely]] {
    return fail(ScanoutError::BadArgument, Mdp4Error::BadArgument);
  }
  blocks_ = choose_mdp4_path(request.type, request.controller);
  if (!blocks_.valid) [[unlikely]] return fail(ScanoutError::NoIntf, Mdp4Error::BadArgument);
  const PixelFormat* format = find_format(FormatId::Xrgb8888, false);
  if (format == nullptr) [[unlikely]] return fail(ScanoutError::BadArgument, Mdp4Error::BadArgument);
  const uint64_t frame_us = uint64_t{m.htotal} * m.vtotal * 1000 / request.pixel_khz;
  frame_us_ = frame_us == 0 ? 1 : frame_us > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(frame_us);

  Mdp4Timing timing(mdp_, blocks_.timing);
  if (const Mdp4Error e = timing.program(m); e != Mdp4Error::None) [[unlikely]] return fail(ScanoutError::BadArgument, e);
  Mdp4Dma dma(mdp_, blocks_.dma);
  Mdp4DmaConfig dma_config;
  dma_config.bpc = static_cast<uint8_t>(panel_bpc_bits(request.panel.bpc_g));
  dma_config.dither = dma_config.bpc < 8;   // a 6-bit link gets the 8-bit picture dithered down
  if (const Mdp4Error e = dma.set_config(dma_config); e != Mdp4Error::None) [[unlikely]] return fail(ScanoutError::BadArgument, e);
  if (const Mdp4Error e = dma.set_source_overlay(s.width, s.height); e != Mdp4Error::None) [[unlikely]] {
    return fail(ScanoutError::BadArgument, e);
  }
  dma.select_interface(blocks_.intf);
  Mdp4Overlay overlay(mdp_, blocks_.ovlp);
  if (const Mdp4Error e = overlay.set_output(s.width, s.height); e != Mdp4Error::None) [[unlikely]] return fail(ScanoutError::BadArgument, e);
  if (const Mdp4Error e = mdp4_program_pipe(mdp_, blocks_.pipe, *format, Mdp4PipePlane{s.address, s.pitch, s.width, s.height});
      e != Mdp4Error::None) [[unlikely]] {
    return fail(ScanoutError::BadArgument, e);
  }
  staged_ = true;
  if (const Mdp4Error e = mdp4_stage_pipe(mdp_, blocks_.pipe, blocks_.ovlp, mdp_reg::mdp_mixer_stage_id::kStageBase); e != Mdp4Error::None)
      [[unlikely]] {
    return fail(ScanoutError::Block, e);
  }
  mdp4_flush(mdp_, overlay.flush_bit() | mdp4_pipe_flush(blocks_.pipe));
  // The interface's interrupts, then its timing engine; the first vsync takes the flushed registers (10.4).
  __atomic_store_n(&underruns_, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&vsync_bit_, blocks_.vsync_irq, __ATOMIC_RELEASE);
  __atomic_store_n(&underrun_bit_, blocks_.underrun_irq, __ATOMIC_RELEASE);
  core_.interrupts()->enable(blocks_.vsync_irq | blocks_.underrun_irq);
  const uint32_t seen = vsyncs();
  timing.set_enabled(true);
  engine_on_ = true;
  if (!wait_vsync(seen)) [[unlikely]] return fail(ScanoutError::Commit, Mdp4Error::Timeout);
  // Only underruns stay enabled while the path runs.
  __atomic_store_n(&vsync_bit_, 0, __ATOMIC_RELEASE);
  core_.interrupts()->disable(blocks_.vsync_irq);
  active_ = true;
  return ScanoutError::None;
}

ScanoutError Mdp4Scanout::flip(uint64_t address) {
  if (!active_ || core_.interrupts() == nullptr) [[unlikely]] return ScanoutError::NotActive;
  if (address >= kAddressLimit) [[unlikely]] {
    error_ = Mdp4Error::BadArgument;
    return ScanoutError::BadArgument;
  }
  mdp_.write32(pipe_reg(blocks_.pipe, r::kPipeSrcp0Base), static_cast<uint32_t>(address));
  __atomic_store_n(&vsync_bit_, blocks_.vsync_irq, __ATOMIC_RELEASE);
  core_.interrupts()->enable(blocks_.vsync_irq);
  const uint32_t seen = vsyncs();
  mdp4_flush(mdp_, mdp4_pipe_flush(blocks_.pipe));
  const bool done = wait_vsync(seen);
  __atomic_store_n(&vsync_bit_, 0, __ATOMIC_RELEASE);
  core_.interrupts()->disable(blocks_.vsync_irq);
  if (!done) [[unlikely]] {
    error_ = Mdp4Error::Timeout;
    return ScanoutError::Commit;
  }
  return ScanoutError::None;
}

void Mdp4Scanout::disable() {
  if (!active_) return;
  undo();
}

void Mdp4Scanout::undo() {
  active_ = false;
  if (engine_on_) {
    // The timing engine off; it stops at the end of the frame it is in.
    Mdp4Timing(mdp_, blocks_.timing).set_enabled(false);
    time_.delay_us(frame_us_);
    engine_on_ = false;
  }
  const uint32_t bits = __atomic_load_n(&vsync_bit_, __ATOMIC_RELAXED) | __atomic_load_n(&underrun_bit_, __ATOMIC_RELAXED);
  __atomic_store_n(&vsync_bit_, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&underrun_bit_, 0, __ATOMIC_RELEASE);
  if (bits != 0) {
    if (Mdp4Interrupts* irqs = core_.interrupts()) irqs->disable(bits);
  }
  if (staged_) {
    // The pipe off its mixer stage.
    (void)mdp4_stage_pipe(mdp_, blocks_.pipe, blocks_.ovlp, mdp_reg::mdp_mixer_stage_id::kStageUnused);
    mdp4_flush(mdp_, mdp4_overlay_flush(blocks_.ovlp) | mdp4_pipe_flush(blocks_.pipe));
    staged_ = false;
  }
}

bool Mdp4Scanout::handle_interrupt() {
  Mdp4Interrupts* irqs = core_.interrupts();
  if (irqs == nullptr) [[unlikely]] return false;
  const uint32_t pending = irqs->handle();
  if ((pending & __atomic_load_n(&vsync_bit_, __ATOMIC_ACQUIRE)) != 0) __atomic_add_fetch(&vsyncs_, 1, __ATOMIC_RELAXED);
  if ((pending & __atomic_load_n(&underrun_bit_, __ATOMIC_ACQUIRE)) != 0) __atomic_add_fetch(&underruns_, 1, __ATOMIC_RELAXED);
  return pending != 0;
}

}  // namespace hardware::qcom_display
