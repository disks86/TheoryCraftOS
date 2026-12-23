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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayScanout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdssPower.hpp"

namespace hardware::qcom_display {

namespace {

constexpr StringView kMemoryPaths[2] = {"mdp0-mem", "mdp1-mem"};

uint32_t saturate_kbits(uint64_t kbytes) { return kbytes > 0xffffffffu / 8 ? 0xffffffffu : static_cast<uint32_t>(kbytes * 8); }

bool has_path(const driver::PlatformDevice& device, StringView name) {
  return device.reference(driver::PlatformReferenceKind::Interconnect, name) != nullptr;
}

}  // namespace

ScanoutError DpuScanout::check_bandwidth(const ScanoutRequest& request, uint32_t mixers) {
  (void)mixers;
  const DisplayMode& m = request.mode;
  PerfMode mode{m.hdisplay, m.vtotal, m.vsync_start - m.vdisplay, m.vsync_end - m.vsync_start, m.vtotal - m.vsync_end, m.refresh_hz};
  PerfFetch fetches[kMaxPipes];
  for (uint32_t i = 0; i < pipe_count_; ++i)
    fetches[i] = PerfFetch{format_, plans_[i].rect.src_w, plans_[i].rect.src_h, plans_[i].rect.dst_w, plans_[i].rect.dst_h};
  CrtcPerf crtc{};
  if (compute_crtc_perf(catalog_, mode, ArrayView<const PerfFetch>(fetches, pipe_count_), true, &crtc) != PerfError::None) [[unlikely]]
    return ScanoutError::BadArgument;
  uint32_t paths = 0;
  if (bus_.device)
    for (const StringView& name : kMemoryPaths) paths += has_path(*bus_.device, name);
  const uint64_t max_clk = bus_.max_core_clk_hz != 0 ? bus_.max_core_clk_hz : crtc.core_clk_hz;
  const PerfError error = compute_vote(catalog_, ArrayView<const CrtcPerf>(&crtc, 1), max_clk, paths == 0 ? 1 : paths, &vote_);
  if (error == PerfError::BandwidthExceeded) [[unlikely]] return ScanoutError::BandwidthExceeded;
  if (error != PerfError::None) [[unlikely]] return ScanoutError::BadArgument;
  return ScanoutError::None;
}

void DpuScanout::vote(uint64_t avg_kbytes, uint64_t peak_kbytes) {
  if (!bus_.resources || !bus_.device) return;
  for (const StringView& name : kMemoryPaths) {
    if (!has_path(*bus_.device, name)) continue;
    // A path the platform cannot vote on (Unsupported) is left as it is; the display still runs at the firmware's bandwidth.
    (void)bus_.resources->set_bandwidth(*bus_.device, name, saturate_kbits(avg_kbytes), saturate_kbits(peak_kbytes));
  }
}

ScanoutError DpuScanout::program_pipe(const PipePlan& plan, const ScanoutRequest& request) {
  const SsppConfig* config = catalog_.find_sspp(plan.id);
  if (!config) [[unlikely]] return block(BlockError::NoSuchBlock);
  Sspp sspp(mdp_, catalog_, *config);
  SsppFormatSetup setup;
  setup.format = format_;
  BlockError error = sspp.set_format(SsppRectIndex::Solo, setup, SsppUbwc{ubwc::kNone, 0, 0});
  if (error != BlockError::None) [[unlikely]] return block(error);
  error = sspp.set_rect(SsppRectIndex::Solo, plan.rect);
  if (error != BlockError::None) [[unlikely]] return block(error);
  SurfaceBuffer buffer{};
  buffer.address[0] = request.surface.address;
  buffer.pitch[0] = request.surface.pitch;
  SurfaceLayout layout{};
  error = layout_surface(*format_, request.surface.width, request.surface.height, buffer, &layout);
  if (error != BlockError::None) [[unlikely]] return block(error);
  error = sspp.set_addresses(SsppRectIndex::Solo, layout);
  if (error != BlockError::None) [[unlikely]] return block(error);
  if (config->features & feature::kSsppSmartDmaV2) {
    error = sspp.set_multirect(SsppRectIndex::Solo, MultirectMode::None);
    if (error != BlockError::None) [[unlikely]] return block(error);
  }
  error = sspp.set_zero_pixel_extension(*format_, plan.rect.src_w, plan.rect.src_h);
  if (error != BlockError::None) [[unlikely]] return block(error);
  error = sspp.set_qos(SsppRectIndex::Solo, *format_, plan.rect.src_w, true, false);
  if (error != BlockError::None) [[unlikely]] return block(error);
  // 7.2 step 5: the client's OT limit and QoS remap when the pipe is first used. A halt that was not acknowledged leaves the limit
  // written (5.14); the fetch still works, so it does not stop the path.
  const ClockClientRef clock = ClockClientRef::for_sspp(plan.id);
  const OtLimitRequest ot{config->xin_id, false, false, plan.rect.src_w, plan.rect.src_h, request.mode.refresh_hz};
  if (vbif_.set_ot_limit(ot, &top_, clock) == OtResult::BadClient) [[unlikely]] return block(BlockError::BadArgument);
  if (catalog_.vbif->features & feature::kVbifQosRemap) {
    error = vbif_.set_qos_remap(config->xin_id, true, &top_, clock);
    if (error != BlockError::None) [[unlikely]] return block(error);
  }
  const CtlError flushed = ctl_->flush_sspp(plan.id);
  if (flushed != CtlError::None) [[unlikely]] return ctl(flushed);
  return ScanoutError::None;
}

ScanoutError DpuScanout::program_mixers(uint32_t mixers, uint32_t mixer_width, uint32_t height) {
  for (uint32_t m = 0; m < mixers; ++m) {
    const LmConfig* config = catalog_.find_lm(res_.lm[m]);
    if (!config) [[unlikely]] return block(BlockError::NoSuchBlock);
    Lm lm(mdp_, catalog_, *config);
    BlockError error = lm.set_output(mixer_width, height, m == 1);
    if (error != BlockError::None) [[unlikely]] return block(error);
    lm.set_border_color(BorderColor{0, 0, 0, 0});
    error = lm.set_alpha_out(0);
    if (error != BlockError::None) [[unlikely]] return block(error);
    // The pipes on this mixer: one, or two side by side in the base stage (source split on one mixer).
    StagedPipe staged[kMaxPipes];
    StageSource sources[kMaxPipes];
    uint32_t count = 0;
    for (uint32_t p = 0; p < pipe_count_; ++p) {
      if (plans_[p].mixer != m) continue;
      staged[count] = StagedPipe{plans_[p].id, 0, 0};
      sources[count] = StageSource{plans_[p].id, 0};
      ++count;
    }
    if (catalog_.lm_source_select()) {
      error = lm.clear_stage_sources();
      if (error == BlockError::None && count != 0) error = lm.set_stage_sources(0, sources[0], count > 1 ? &sources[1] : nullptr);
      if (error != BlockError::None) [[unlikely]] return block(error);
    } else {
      const CtlError staged_error = ctl_->set_blend_stages(res_.lm[m], ArrayView<const StagedPipe>(staged, count));
      if (staged_error != CtlError::None) [[unlikely]] return ctl(staged_error);
    }
    // PINGPONG: the dither of a panel with fewer than 8 bits per component (5.10); otherwise the dither is off.
    const PingpongConfig* pp_config = catalog_.find_pingpong(res_.pingpong[m]);
    if (!pp_config) [[unlikely]] return block(BlockError::NoSuchBlock);
    Pingpong pp(mdp_, catalog_, *pp_config);
    const bool six_bit = request_.panel.bpc_g < 3 || request_.panel.bpc_b < 3 || request_.panel.bpc_r < 3;
    if (six_bit) {
      error = pp.set_dither(dither_for_6bpc_panel());
      if (error != BlockError::None) [[unlikely]] return block(error);
    } else if (pp_config->dither_len != 0) {
      (void)pp.disable_dither();
    }
    const CtlError flushed = ctl_->flush_mixer(res_.lm[m]);
    if (flushed != CtlError::None) [[unlikely]] return ctl(flushed);
  }
  return ScanoutError::None;
}

ScanoutError DpuScanout::enable(const ScanoutRequest& request) {
  disable();
  rm_error_ = RmError::None;
  block_error_ = BlockError::None;
  ctl_error_ = CtlError::None;
  commit_error_ = CommitError::None;
  request_ = request;
  const DisplayMode& m = request.mode;
  const ScanoutSurface& surface = request.surface;
  if (surface.address == 0 || surface.width != m.hdisplay || surface.height != m.vdisplay || request.pixel_khz == 0 || m.refresh_hz == 0)
      [[unlikely]]
    return ScanoutError::BadArgument;
  intf_cfg_ = catalog_.find_intf_for(request.type, request.controller);
  if (!intf_cfg_) [[unlikely]] return ScanoutError::NoIntf;
  if (intf_cfg_->irq_vsync == 0) [[unlikely]] return ScanoutError::Interrupt;
  format_ = find_format(FormatId::Xrgb8888, false);
  if (!format_) [[unlikely]] return ScanoutError::BadArgument;
  // The INTF timing first: a mode its formulas refuse never reaches the hardware.
  IntfTiming timing{};
  if (compute_intf_timing(m, request.type, request.options, &timing) != BlockError::None) [[unlikely]] return ScanoutError::BadArgument;

  // 12.8: one mixer, or a pair joined by MERGE_3D when the line is wider than one mixer. A line wider than one fetch on a DPU without
  // source split (two pipes side by side on one mixer) also takes the pair, one pipe per mixer (SC7280: 2560-wide mixer, 2400-wide fetch).
  const uint32_t max_mixer = catalog_.caps->max_mixer_width;
  const bool fetch_too_wide = m.hdisplay > catalog_.caps->max_linewidth && !catalog_.caps->has_src_split;
  mixer_count_ = m.hdisplay > max_mixer || fetch_too_wide ? 2 : 1;
  if (mixer_count_ == 2 && ((m.hdisplay & 1) != 0 || m.hdisplay / 2 > max_mixer || !catalog_.caps->has_3d_merge)) [[unlikely]]
    return ScanoutError::BadArgument;
  const uint32_t mixer_width = m.hdisplay / mixer_count_;
  PlaneSplit split{};
  if (!split_plane(catalog_, surface.width, 0, surface.width, mixer_count_ == 2 ? mixer_width : 0, &split)) [[unlikely]]
    return ScanoutError::BadArgument;
  if (mixer_count_ == 1 && split.pipes == 2 && !catalog_.caps->has_src_split) [[unlikely]] return ScanoutError::BadArgument;
  pipe_count_ = split.pipes;
  plans_[0] = PipePlan{SsppId::Vig0, SsppRect{0, 0, split.left_src_w, surface.height, 0, 0, split.left_dst_w, surface.height}, 0};
  if (pipe_count_ == 2) {
    const uint32_t right_dst_x = mixer_count_ == 2 ? 0 : split.left_dst_w;   // a mixer pair: the right mixer starts at its own 0
    plans_[1] = PipePlan{SsppId::Vig0, SsppRect{split.left_src_w, 0, split.right_src_w, surface.height, right_dst_x, 0, split.right_dst_w,
                                                surface.height},
                         static_cast<uint8_t>(mixer_count_ == 2 ? 1 : 0)};
  }
  const ScanoutError bandwidth = check_bandwidth(request, mixer_count_);
  if (bandwidth != ScanoutError::None) [[unlikely]] return bandwidth;

  ResourceRequest wanted;
  wanted.mixers = static_cast<uint8_t>(mixer_count_);
  wanted.merge_3d = mixer_count_ == 2;
  rm_error_ = rm_.reserve(owner_, wanted, &res_);
  if (rm_error_ != RmError::None) [[unlikely]] return ScanoutError::Resources;
  reserved_ = true;
  for (uint32_t p = 0; p < pipe_count_; ++p) {
    rm_error_ = rm_.reserve_pipe(owner_, PipeNeeds{}, &plans_[p].id);
    if (rm_error_ != RmError::None) [[unlikely]] return fail(ScanoutError::Resources);
    pipes_[p] = plans_[p].id;
  }
  const CtlConfig* ctl_config = catalog_.find_ctl(res_.ctl);
  if (!ctl_config) [[unlikely]] return fail(ScanoutError::Resources);
  ctl_.emplace(mdp_, catalog_, *ctl_config);
  ctl_->clear_pending();
  intf_.emplace(mdp_, catalog_, *intf_cfg_);

  for (uint32_t p = 0; p < pipe_count_; ++p) {
    const ScanoutError error = program_pipe(plans_[p], request);
    if (error != ScanoutError::None) [[unlikely]] return error;
  }
  const ScanoutError mixed = program_mixers(mixer_count_, mixer_width, m.vdisplay);
  if (mixed != ScanoutError::None) [[unlikely]] return mixed;
  if (mixer_count_ == 2) {
    const Merge3dConfig* merge = catalog_.find_merge_3d(res_.merge_3d);
    if (!merge) [[unlikely]] return block(BlockError::NoSuchBlock);
    const BlockError error = Merge3d(mdp_, *merge).set_mode(Merge3dMode::HorizontalRowInterleave);
    if (error != BlockError::None) [[unlikely]] return block(error);
    const CtlError flushed = ctl_->flush_merge_3d(res_.merge_3d);
    if (flushed != CtlError::None) [[unlikely]] return ctl(flushed);
  }

  // INTF (5.9): the timing, programmable fetch and (DPU >= 5) the PINGPONG that feeds it: the first of a pair, whose MERGE_3D joins both.
  BlockError error = intf_->program_timing(timing, request.panel);
  if (error != BlockError::None) [[unlikely]] return block(error);
  intf_->set_prog_fetch(compute_prog_fetch(timing, intf_cfg_->prog_fetch_lines_worst_case));
  if (catalog_.ctl_v1()) {
    error = intf_->bind_pingpong(res_.pingpong[0]);
    if (error != BlockError::None) [[unlikely]] return block(error);
  }
  CtlError flushed = ctl_->flush_intf(intf_cfg_->id);
  if (flushed == CtlError::None && request.periph_flush) flushed = ctl_->flush_periph(intf_cfg_->id);
  if (flushed != CtlError::None) [[unlikely]] return ctl(flushed);

  // CTL (12.1).
  path_ = CtlPathConfig{};
  path_.intf = intf_cfg_->id;
  path_.merge_3d = mixer_count_ == 2 ? res_.merge_3d : kNoBlock;
  path_.mode_3d = mixer_count_ == 2 ? static_cast<uint8_t>(Merge3dMode::HorizontalRowInterleave) : 0;
  flushed = ctl_->setup_path(path_);
  if (flushed == CtlError::None && catalog_.fetch_pipe_active()) flushed = ctl_->set_fetch_pipes(ArrayView<const SsppId>(pipes_, pipe_count_));
  if (flushed == CtlError::None && catalog_.lm_source_select()) flushed = ctl_->set_active_mixers(ArrayView<const uint8_t>(res_.lm, mixer_count_));
  if (flushed != CtlError::None) [[unlikely]] return ctl(flushed);

  vote(vote_.avg_kbps_per_path, vote_.peak_kbps > kMdssMemPeakKBps ? vote_.peak_kbps : kMdssMemPeakKBps);
  voted_ = true;
  frame_us_ = uint64_t{m.htotal} * m.vtotal * 1000 / request.pixel_khz + 1000;

  // 10.1 step 5: the flush, the timing engine on with the flushed configuration, the vsync, CTL_FLUSH reading 0.
  commit_.emplace(irqs_, events_, time_, delivered_, *ctl_, CommitMode::Video, CommitInterrupts{intf_cfg_->irq_vsync, 0, 0});
  commit_error_ = commit_->start();
  if (commit_error_ != CommitError::None) [[unlikely]] return fail(ScanoutError::Interrupt);
  if (intf_cfg_->irq_underrun != 0 && irqs_.enable(intf_cfg_->irq_underrun) == IrqStatus::Ok) {
    underrun_enabled_ = true;
    underrun_base_ = events_.count(intf_cfg_->irq_underrun);
  }
  active_ = true;
  commit_error_ = commit_->commit(&DpuScanout::start_timing_engine, this);
  if (commit_error_ != CommitError::None) [[unlikely]] {
    disable();
    return ScanoutError::Commit;
  }
  return ScanoutError::None;
}

void DpuScanout::start_timing_engine(void* context) {
  DpuScanout* self = static_cast<DpuScanout*>(context);
  self->intf_->enable_timing_engine(true);
}

ScanoutError DpuScanout::flip(uint64_t address) {
  if (!active_) [[unlikely]] return ScanoutError::NotActive;
  ScanoutRequest request = request_;
  request.surface.address = address;
  SurfaceBuffer buffer{};
  buffer.address[0] = address;
  buffer.pitch[0] = request.surface.pitch;
  SurfaceLayout layout{};
  block_error_ = layout_surface(*format_, request.surface.width, request.surface.height, buffer, &layout);
  if (block_error_ != BlockError::None) [[unlikely]] return ScanoutError::BadArgument;
  for (uint32_t p = 0; p < pipe_count_; ++p) {
    Sspp sspp(mdp_, catalog_, *catalog_.find_sspp(pipes_[p]));
    block_error_ = sspp.set_addresses(SsppRectIndex::Solo, layout);
    if (block_error_ != BlockError::None) [[unlikely]] return ScanoutError::Block;
    ctl_error_ = ctl_->flush_sspp(pipes_[p]);
    if (ctl_error_ != CtlError::None) [[unlikely]] return ScanoutError::Block;
  }
  request_ = request;
  commit_error_ = commit_->commit();
  return commit_error_ == CommitError::None ? ScanoutError::None : ScanoutError::Commit;
}

void DpuScanout::disable() {
  if (active_) {
    // The timing engine stops at the end of the frame it is in: one frame time for it (Linux waits for the last vsync the same way).
    intf_->enable_timing_engine(false);
    time_.delay_us(frame_us_);
  }
  undo();
}

void DpuScanout::undo() {
  if (ctl_) {
    // The path's blocks out of the CTL and the stages emptied, flushed without a wait (no timing engine runs to latch at a vsync; the
    // hardware takes a flush of an idle path at once).
    ctl_->clear_pending();
    if (path_.intf != kNoBlock) (void)ctl_->reset_path(path_);
    for (uint32_t m = 0; m < mixer_count_ && res_.lm[m] != kNoBlock; ++m) {
      if (catalog_.lm_source_select()) {
        if (const LmConfig* config = catalog_.find_lm(res_.lm[m])) (void)Lm(mdp_, catalog_, *config).clear_stage_sources();
      } else {
        (void)ctl_->set_blend_stages(res_.lm[m], ArrayView<const StagedPipe>());
      }
      (void)ctl_->flush_mixer(res_.lm[m]);
    }
    if (catalog_.fetch_pipe_active()) (void)ctl_->set_fetch_pipes(ArrayView<const SsppId>());
    if (catalog_.lm_source_select()) (void)ctl_->set_active_mixers(ArrayView<const uint8_t>());
    for (uint32_t p = 0; p < pipe_count_; ++p) (void)ctl_->flush_sspp(pipes_[p]);
    if (path_.merge_3d != kNoBlock) (void)ctl_->flush_merge_3d(path_.merge_3d);
    if (intf_cfg_) (void)ctl_->flush_intf(intf_cfg_->id);
    ctl_->trigger_flush();
  }
  if (intf_ && catalog_.ctl_v1()) (void)intf_->bind_pingpong(kNoBlock);
  if (commit_) commit_->stop();
  if (underrun_enabled_) (void)irqs_.disable(intf_cfg_->irq_underrun);
  if (voted_) vote(0, kMdssMemPeakKBps);   // back to the wrapper's own vote (4.4)
  if (reserved_) rm_.release(owner_);
  commit_.reset();
  intf_.reset();
  ctl_.reset();
  res_ = DisplayResources{};
  path_ = CtlPathConfig{};
  pipe_count_ = 0;
  mixer_count_ = 0;
  reserved_ = active_ = voted_ = underrun_enabled_ = false;
}

}  // namespace hardware::qcom_display
