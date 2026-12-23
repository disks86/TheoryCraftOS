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

// The MDP4 display path (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.17, 7.4, 10.4, 14.3; the MDP4 part of the Mdp4Mdp5Registers
// companion) that shows one linear XRGB8888 surface on one interface:
//   mdp4_program_pipe  a pipe fetching one unscaled plane: SRC_SIZE / SRC_XY / DST_SIZE / DST_XY, SRCP0_BASE, SRC_STRIDE_A, SRC_FORMAT
//                      and SRC_UNPACK from the Formats companion, OP_MODE 0 (no scaling, no CSC);
//   Mdp4Scanout        the path (IScanout). HDMI goes out of the DTV timing engine, fed by DMA_E from overlay mixer 1 (OVLP1) with the
//                      pipe RGB2; a DSI video panel out of the DSI timing engine, fed by DMA_P from OVLP0 with RGB1. In order: the timing
//                      engine's timing (5.16 formulas), the DMA engine's CONFIG (the link's bits per component, dither below 8) and its
//                      source the overlay (DMA_E quantisation for DTV), DISP_INTF_SEL, the overlay output size, the pipe, the pipe on the
//                      mixer's base stage (LAYERMIXER_IN_CFG), OVERLAY_FLUSH of the overlay and the pipe, the vsync and underrun interrupts
//                      of the interface, the timing engine on; the commit is complete at the interface's next vsync (10.4; 84 ms).
// The LCDC / LVDS output is not a path here: an LVDS panel needs its panel description (status file, N10).
//
// Concurrency: thread context only (the display device's lock), except handle_interrupt(), which the instance calls from the MDP4 line's
// interrupt routine (registers and atomics only). Without a delivered line the wait loop calls it itself.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayScanoutPath.hpp"

namespace hardware::qcom_display {

// SRC_FORMAT in the MDP4 layout (companion: FRAME_FORMAT [30:29] linear, CHROMA_SAMP [27:26], FETCH_PLANES [20:19], UNPACK_COUNT
// [14:13]); false for a tiled, UBWC or 10-bit format.
[[nodiscard]] bool mdp4_src_format(const PixelFormat& format, uint32_t* out);

struct Mdp4PipePlane {
  uint64_t address = 0;
  uint32_t pitch = 0;
  uint32_t width = 0, height = 0;
};
// BadArgument for a YUV, multi-plane or non-linear format, a size of 0 or above 16 bits, a pitch below the row or above 16 bits, an
// address range beyond 32 bits.
[[nodiscard]] Mdp4Error mdp4_program_pipe(driver::IRegisterSpace& mdp, Mdp4Pipe pipe, const PixelFormat& format, const Mdp4PipePlane& plane);

// The blocks of one interface's path.
struct Mdp4PathBlocks {
  bool valid = false;
  Mdp4TimingKind timing = Mdp4TimingKind::Dtv;
  Mdp4DmaId dma = Mdp4DmaId::E;
  uint8_t ovlp = 1;             // overlay mixer, also the LAYERMIXER_IN_CFG mixer number
  Mdp4Pipe pipe = Mdp4Pipe::Rgb2;
  Mdp4Intf intf = Mdp4Intf::LcdcDtv;
  uint32_t vsync_irq = 0, underrun_irq = 0;
};
// HDMI: DTV, DMA_E, OVLP1, RGB2; DSI controller 0 (MDP4 has one DSI video path): DSI, DMA_P, OVLP0, RGB1. Other types: not valid.
Mdp4PathBlocks choose_mdp4_path(IntfType type, uint8_t controller);

class Mdp4Scanout final : public IScanout {
 public:
  static constexpr uint32_t kVsyncPollUs = 1000, kVsyncTimeoutUs = 84'000;

  // `delivered`: the instance calls handle_interrupt() from the MDP4 line; otherwise the wait loop polls.
  Mdp4Scanout(driver::IRegisterSpace& mdp, Mdp4Core& core, driver::ITimeSource& time, bool delivered)
      : mdp_(mdp), core_(core), time_(time), delivered_(delivered) {}
  ~Mdp4Scanout() { disable(); }
  Mdp4Scanout(const Mdp4Scanout&) = delete;
  Mdp4Scanout& operator=(const Mdp4Scanout&) = delete;

  [[nodiscard]] ScanoutError enable(const ScanoutRequest& request) override;
  void disable() override;
  bool active() const override { return active_; }
  // Sizes and timing values that fit their 16-bit fields; the row fits SRC_STRIDE_A.
  bool mode_fits(const DisplayMode& mode, uint32_t pixel_khz) const override;
  // SRCP0_BASE and OVERLAY_FLUSH of the pipe; the change is taken at the next vsync, which is waited for.
  [[nodiscard]] ScanoutError flip(uint64_t address);

  // The interrupt routine's part: acknowledges what is pending and counts the path's vsyncs and underruns. True when something of ours
  // was pending.
  bool handle_interrupt();
  uint32_t underruns() const { return __atomic_load_n(&underruns_, __ATOMIC_RELAXED); }
  uint32_t vsyncs() const { return __atomic_load_n(&vsyncs_, __ATOMIC_RELAXED); }
  const Mdp4PathBlocks& blocks() const { return blocks_; }
  Mdp4Error mdp4_error() const { return error_; }

 private:
  [[nodiscard]] ScanoutError fail(ScanoutError error, Mdp4Error detail) {
    error_ = detail;
    undo();
    return error;
  }
  // Waits until the vsync count moves past `seen` (the vsync interrupt must be enabled).
  [[nodiscard]] bool wait_vsync(uint32_t seen);
  void undo();

  driver::IRegisterSpace& mdp_;
  Mdp4Core& core_;
  driver::ITimeSource& time_;
  bool delivered_;
  Mdp4PathBlocks blocks_{};
  uint32_t frame_us_ = 0;
  uint32_t vsync_bit_ = 0, underrun_bit_ = 0;   // read by the interrupt routine
  uint32_t vsyncs_ = 0, underruns_ = 0;         // written by the interrupt routine
  bool active_ = false, staged_ = false, engine_on_ = false;
  Mdp4Error error_ = Mdp4Error::None;
};

}  // namespace hardware::qcom_display
