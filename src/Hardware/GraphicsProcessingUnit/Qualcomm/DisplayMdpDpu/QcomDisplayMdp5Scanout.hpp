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

// The MDP5 display path (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.16, 7.3, 9.4, 10.4, 14.3; the MDP5 part of the Mdp4Mdp5Registers
// companion; the per-SoC blocks of the Mdp5Catalog companion) that shows one linear XRGB8888 surface on one interface in video mode:
//   Mdp5Pipe     a source pipe fetching one unscaled plane: sizes and position (SRC_IMG_SIZE, SRC_SIZE, SRC_XY, OUT_SIZE, OUT_XY), the
//                plane address and stride, SRC_FORMAT and SRC_UNPACK from the Formats companion, SRC_OP_MODE, and, by the pipe's
//                capabilities, the zero software pixel extension (5.6.3, REQ_PIXELS = the source size), decimation off, the QSEED2
//                scaler off with unity phase steps (`(src << 21) / dst`), the VIG CSC off;
//   Mdp5Scanout  the path (IScanout): the INTF wired to the output's type (`intf.connect`, the n-th one for DSI controller n), an RGB
//                pipe (else DMA, else VIG) with an SMP client, the first display mixer, CTL 0; then in order the SMP blocks for two lines
//                of the plane, the pipe, the mixer (LM_OUT_SIZE, border colour black, no blend stage), CTL_OP (the INTF, video mode),
//                the pipe on the mixer's base stage, DISP_INTF_SEL, the INTF timing of 5.16, the INTF underrun interrupt, one CTL flush of
//                the pipe, the mixer (and the CTL bit for the new blend configuration) and the timing engine, TIMING_ENGINE_EN = 1,
//                and the commit is complete when CTL_FLUSH reads 0 for the flushed bits (5.16; 84 ms).
// Modes wider than one mixer (`lm.max_width`) are not offered: carrying them needs a right mixer paired with the left one, and the
// document does not say which mixer pairs with which (status file, "Open gaps").
//
// Concurrency: thread context only (the display device's lock), except handle_interrupt(), which the MDSS chained dispatch calls for
// the MDP child in the interrupt routine (registers and atomics only).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayScanoutPath.hpp"

namespace hardware::qcom_display {

// SRC_FORMAT in the MDP5 layout (companion: CHROMA_SAMP [24:23], FETCH_TYPE [20:19], UNPACK_COUNT [13:12]) for a linear format; false
// for a tiled, UBWC or 10-bit format, which the MDP5 pipes do not fetch.
[[nodiscard]] bool mdp5_src_format(const PixelFormat& format, uint32_t* out);

// One plane in memory, shown unscaled at the mixer's origin.
struct Mdp5PipePlane {
  uint64_t address = 0;
  uint32_t pitch = 0;
  uint32_t width = 0, height = 0;
};

class Mdp5Pipe {
 public:
  Mdp5Pipe(driver::IRegisterSpace& mdp, const Mdp5Config& config, uint32_t pipe) : mdp_(mdp), config_(config), pipe_(pipe) {}
  bool present() const { return config_.pipe_base(pipe_) != 0; }
  // Everything the pipe needs to fetch `plane` (see the file comment). BadArgument for a YUV or non-linear format (the path has no CSC
  // set-up), a size of 0 or above 16 bits, a pitch below the row or above 16 bits, an address beyond 32 bits; NotPresent for a pipe the SoC
  // does not have.
  [[nodiscard]] Mdp5Error program(const PixelFormat& format, const Mdp5PipePlane& plane);
  // SRC0_ADDR only (a flip of a buffer with the same layout).
  [[nodiscard]] Mdp5Error set_address(uint64_t address);
  uint32_t flush_bit() const { return mdp5_pipe_flush(pipe_); }
  uint32_t number() const { return pipe_; }

 private:
  uint32_t reg(uint32_t offset) const { return config_.pipe_base(pipe_) + offset; }
  driver::IRegisterSpace& mdp_;
  const Mdp5Config& config_;
  uint32_t pipe_;
};

// The blocks the path uses on a configuration (choose_mdp5_path); `intf` -1 when no INTF is wired to the type.
struct Mdp5PathBlocks {
  int8_t intf = -1;
  uint8_t pipe = 0;   // mdp5_pipe; 0 when no pipe can be used
  int8_t lm = -1;     // index into lm.instances
  uint8_t intf_type = 0;
  Mdp5IntfKind kind = Mdp5IntfKind::Hdmi;
};
// The INTF for `type` / `controller`, the first RGB, DMA or VIG pipe that exists (with an SMP client on SoCs with SMP), and the first
// mixer with the display capability.
Mdp5PathBlocks choose_mdp5_path(const Mdp5Config& config, IntfType type, uint8_t controller);

class Mdp5Scanout final : public IScanout {
 public:
  static constexpr uint32_t kCtl = 0;   // the one display path uses CTL 0

  // `core` must be brought up before enable() and mode_fits() are useful (its configuration chooses the blocks).
  Mdp5Scanout(driver::IRegisterSpace& mdp, Mdp5Core& core, driver::ITimeSource& time) : mdp_(mdp), core_(core), time_(time) {}
  ~Mdp5Scanout() { disable(); }
  Mdp5Scanout(const Mdp5Scanout&) = delete;
  Mdp5Scanout& operator=(const Mdp5Scanout&) = delete;

  [[nodiscard]] ScanoutError enable(const ScanoutRequest& request) override;
  void disable() override;
  bool active() const override { return active_; }
  // A size one mixer and one pipe take, an SMP pool large enough for two lines of it, timing values that fit the INTF registers.
  bool mode_fits(const DisplayMode& mode, uint32_t pixel_khz) const override;
  // A new buffer of the same layout: SRC0_ADDR and the pipe's flush, complete at the next vsync.
  [[nodiscard]] ScanoutError flip(uint64_t address);

  // The interrupt routine's part (the MDP child of the MDSS wrapper): acknowledges what is pending and counts INTF underruns. True when
  // something of ours was pending.
  bool handle_interrupt();
  uint32_t underruns() const { return __atomic_load_n(&underruns_, __ATOMIC_RELAXED); }

  const Mdp5PathBlocks& blocks() const { return blocks_; }
  Mdp5Error mdp5_error() const { return error_; }

 private:
  [[nodiscard]] ScanoutError fail(ScanoutError error, Mdp5Error detail) {
    error_ = detail;
    undo();
    return error;
  }
  void undo();

  driver::IRegisterSpace& mdp_;
  Mdp5Core& core_;
  driver::ITimeSource& time_;
  Mdp5PathBlocks blocks_{};
  uint32_t frame_us_ = 0;
  uint32_t staged_flush_ = 0;
  uint32_t underrun_bit_ = 0;   // read by the interrupt routine
  uint32_t underruns_ = 0;      // written by the interrupt routine
  bool active_ = false, smp_taken_ = false, staged_ = false, engine_on_ = false, selected_ = false;
  Mdp5Error error_ = Mdp5Error::None;
};

}  // namespace hardware::qcom_display
