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

// One DPU display path in video mode that shows a linear XRGB8888 framebuffer on one INTF (docs/Hardware/Qualcomm/DisplayMdpDpu.md
// 3.1, 10.1, 12.1, 12.8, 15.1): the blocks reserved by the resource manager (12.8: one mixer, or a mixer pair joined by MERGE_3D when
// the mode is wider than one mixer), the plane split over one or two source pipes (12.8), and the programming of 10.1 in order:
//   SSPP  format, rectangles, plane addresses and strides, zero pixel extension, QoS (15.2), and the VBIF OT limit and QoS remap of
//         the pipe's client (7.2 step 5: "when the pipe is first used");
//   LM    output size (OP_MODE bit 31 for the right mixer), border colour black, the base stage (CTL LAYER on DPU < 12, LM source select
//         on DPU >= 12);
//   PINGPONG dither for 6-bit panels (5.10), MERGE_3D for a mixer pair (5.11);
//   INTF  the timing of 5.9 with programmable fetch, the PINGPONG mux (DPU >= 5);
//   CTL   the path (12.1), FETCH_PIPE_ACTIVE (DPU >= 7), LAYER_ACTIVE (DPU >= 12), and the flush of every block with the PERIPH bit when
//         the DP controller wants it (12.7.5); then the INTF timing engine is turned on right after the flush and the commit waits for
//         the vsync and the cleared CTL_FLUSH (10.1 step 5).
// Before anything is programmed, the mode is checked against the bandwidth of 15.1 (BandwidthExceeded rejects it), and the vote is
// placed on the MDSS memory paths.
//
// The framebuffer is never scaled: the surface is the mode's size (DMA pipes have no scaler, and a 1:1 fetch is what a desktop wants).
//
// Concurrency: thread context only; the display device serializes every call with its lock. The interrupt routine only dispatches into
// IrqEvents (QcomDisplayCommit.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCommit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCtl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIntf.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayLm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayPingpong.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayResources.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayScanoutPath.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplaySspp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTop.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayVbif.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_display {

// The bus side of the path: where the bandwidth vote goes. `device` is the node whose interconnects are `mdp0-mem` / `mdp1-mem` (the
// DPU node when it lists them, else the MDSS node); null resources: no vote is placed (the check of 15.1 still runs).
struct ScanoutBus {
  driver::IResourceControl* resources = nullptr;
  const driver::PlatformDevice* device = nullptr;
  uint64_t max_core_clk_hz = 0;      // DpuLimits::max_core_clk_hz
};

class DpuScanout final : public IScanout {
 public:
  static constexpr uint32_t kMaxPipes = 2, kMaxMixers = 2;

  DpuScanout(driver::IRegisterSpace& mdp, const Catalog& catalog, Top& top, Vbif& vbif, DpuInterrupts& irqs, IrqEvents& events,
             ResourceManager& rm, driver::ITimeSource& time, bool delivered, uint8_t owner, const ScanoutBus& bus)
      : mdp_(mdp), catalog_(catalog), top_(top), vbif_(vbif), irqs_(irqs), events_(events), rm_(rm), time_(time), delivered_(delivered),
        owner_(owner), bus_(bus) {}
  ~DpuScanout() { disable(); }
  DpuScanout(const DpuScanout&) = delete;
  DpuScanout& operator=(const DpuScanout&) = delete;

  // The whole path for `request` (an enabled path is disabled first). On failure nothing stays reserved, the INTF is off and the error
  // says where it stopped.
  [[nodiscard]] ScanoutError enable(const ScanoutRequest& request) override;
  // A new buffer of the same size and pitch: the plane addresses and an SSPP flush, completed at the next vsync.
  [[nodiscard]] ScanoutError flip(uint64_t address);
  // Timing engine off, one frame for it to stop, the path's blocks removed from the CTL and flushed, the vsync interrupt off, the
  // bandwidth vote back to the wrapper's, the blocks released.
  void disable() override;

  bool active() const override { return active_; }
  // The DPU path refuses nothing up front: the resource manager and the bandwidth check of enable() decide.
  bool mode_fits(const DisplayMode&, uint32_t) const override { return true; }
  const DisplayResources& resources() const { return res_; }
  uint8_t pipe_count() const { return pipe_count_; }
  SsppId pipe(uint32_t i) const { return pipes_[i]; }
  uint8_t intf_id() const { return intf_ ? intf_->id() : kNoBlock; }
  RmError rm_error() const { return rm_error_; }
  BlockError block_error() const { return block_error_; }
  CtlError ctl_error() const { return ctl_error_; }
  CommitError commit_error() const { return commit_error_; }
  // Underrun interrupts of the INTF seen since enable (the interrupt is enabled with the path).
  uint32_t underruns() const { return intf_cfg_ ? events_.count(intf_cfg_->irq_underrun) - underrun_base_ : 0; }
  const PerfVote& vote() const { return vote_; }

 private:
  struct PipePlan {
    SsppId id;
    SsppRect rect;
    uint8_t mixer;   // index into res_.lm
  };
  [[nodiscard]] ScanoutError fail(ScanoutError error) {
    undo();
    return error;
  }
  [[nodiscard]] ScanoutError block(BlockError error) {
    block_error_ = error;
    return fail(ScanoutError::Block);
  }
  [[nodiscard]] ScanoutError ctl(CtlError error) {
    ctl_error_ = error;
    return fail(ScanoutError::Block);
  }
  [[nodiscard]] ScanoutError check_bandwidth(const ScanoutRequest& request, uint32_t mixers);
  void vote(uint64_t avg_kbytes, uint64_t peak_kbytes);
  [[nodiscard]] ScanoutError program_pipe(const PipePlan& plan, const ScanoutRequest& request);
  [[nodiscard]] ScanoutError program_mixers(uint32_t mixers, uint32_t mixer_width, uint32_t height);
  void undo();
  static void start_timing_engine(void* context);

  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  Top& top_;
  Vbif& vbif_;
  DpuInterrupts& irqs_;
  IrqEvents& events_;
  ResourceManager& rm_;
  driver::ITimeSource& time_;
  bool delivered_;
  uint8_t owner_;
  ScanoutBus bus_;

  DisplayResources res_{};
  bool reserved_ = false, active_ = false, voted_ = false, underrun_enabled_ = false;
  PipePlan plans_[kMaxPipes] = {};
  SsppId pipes_[kMaxPipes] = {};
  uint8_t pipe_count_ = 0;
  uint32_t mixer_count_ = 0;
  CtlPathConfig path_{};
  ScanoutRequest request_{};
  const IntfConfig* intf_cfg_ = nullptr;
  const PixelFormat* format_ = nullptr;
  Optional<Ctl> ctl_;
  Optional<Intf> intf_;
  Optional<CommitPath> commit_;
  uint32_t underrun_base_ = 0;
  uint64_t frame_us_ = 0;
  PerfVote vote_{};
  RmError rm_error_ = RmError::None;
  BlockError block_error_ = BlockError::None;
  CtlError ctl_error_ = CtlError::None;
  CommitError commit_error_ = CommitError::None;
};

}  // namespace hardware::qcom_display
