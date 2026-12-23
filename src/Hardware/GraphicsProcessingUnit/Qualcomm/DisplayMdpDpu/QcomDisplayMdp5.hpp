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

// MDP5 (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.16, 7.3, 9.4, 10.4, 14.3; the Mdp4Mdp5Registers and Mdp5Catalog companions):
//   Mdp5Core        the bring-up of 7.3 (clocks, version and configuration, interrupts off, CTL_OP and DISP_INTF_SEL cleared, splash
//                   stop on every interface, IOMMU attach, SMP) and its shut-down / suspend / resume;
//   Mdp5Smp         the shared memory pool: blocks per plane, MMB assignment through SMP_ALLOC_W/R, watermarks, release;
//   Mdp5Ctl         CTL_OP, mixer staging (LAYER / LAYER_EXT, cursors, border colour), flush with the per-SoC mask and the cursor and
//                   blend-trigger rules, completion, CTL_START;
//   Mdp5Mixer       LM out size, per-stage blending (12.3 policies), the split bit;
//   Mdp5Intf        the video timing engine (formulas of 5.16), enable / disable; the command-mode tear check on the PINGPONG;
//   Mdp5Interrupts  INTR_EN / STATUS / CLEAR with the MDP5_IRQ bits;
//   mdp5_phase_step the QSEED2-like scaler step with the 32:1 limit.
// All offsets come from QcomDisplayMdp4Mdp5Registers.hpp (generated); block bases from the configuration of the SoC.
//
// Concurrency: one display path owns these objects and calls them with its device lock held; Mdp5Interrupts::handle runs in the
// interrupt routine and touches only INTR_STATUS / INTR_CLEAR (EN is written by the thread side under the lock).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIntf.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayLm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5Catalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTearCheck.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_display {

enum class Mdp5Error : uint8_t {
  None,
  BadArgument,   // a value outside its field or the configuration's limits
  NotPresent,    // the SoC's configuration has no such block, pipe or SMP client
  NoSpace,       // the SMP pool has too few free blocks
  Timeout,       // CTL_FLUSH did not clear
  DeviceGone,    // MDP_HW_VERSION read all ones
  WrongVersion,  // major is not 1, or the minor has no configuration
  Clock,         // a clock failed (not Unsupported)
  Iommu,         // the IOMMU attach callback failed
  NotRunning,    // the core is not brought up (or suspended)
};

// --- flush bits (CTL_FLUSH, companion) --------------------------------------------------------------------------------------------
// The CTL_FLUSH bit of a pipe (`mdp5_pipe`), 0 for SSPP_NONE or an unknown number.
uint32_t mdp5_pipe_flush(uint32_t pipe);
// LM0..LM5, DSPP0..3, the timing engine of INTF0..3; 0 out of range.
uint32_t mdp5_lm_flush(uint32_t lm_id);
uint32_t mdp5_dspp_flush(uint32_t dspp);
uint32_t mdp5_timing_flush(uint32_t intf);
inline constexpr uint32_t kMdp5FlushWb = mdp_reg::mdp5::kCtlFlushWb, kMdp5FlushCtl = mdp_reg::mdp5::kCtlFlushCtl;

// --- CTL_OP ------------------------------------------------------------------------------------------------------------------------
enum class Mdp5CtlMode : uint8_t { Video, Command, Writeback };
struct Mdp5CtlOpSetup {
  int8_t intf = -1;              // INTF number 0..3; -1 for a virtual (writeback) interface
  Mdp5CtlMode mode = Mdp5CtlMode::Video;
  uint8_t wb = 2;                // writeback block 0..2 (line mode)
  bool pair_right_mixer = false; // a right mixer is paired with the left one (PACK_3D)
};
[[nodiscard]] Mdp5Error mdp5_ctl_op(const Mdp5CtlOpSetup& setup, uint32_t* out);

// --- mixer staging (CTL LAYER / LAYER_EXT) -----------------------------------------------------------------------------------------
// `stage` is the mdp_mixer_stage_id: 1 = base, 2..8 = STAGE0..STAGE6. Cursor pipes (11, 12) go into the LAYER_EXT cursor fields.
struct Mdp5StagedPipe {
  uint8_t pipe;
  uint8_t stage;
};
struct Mdp5LayerRegisters {
  uint32_t layer, layer_ext;
};
// BadArgument for a stage beyond the mixer's stage count (stage - 1 >= nb_stages), a pipe staged twice or two pipes on one blend stage
// other than the base; NotPresent for a pipe the SoC does not have. BORDER_COLOR when no pipe is on the base stage.
[[nodiscard]] Mdp5Error mdp5_encode_layers(const Mdp5Config& config, ArrayView<const Mdp5StagedPipe> pipes, Mdp5LayerRegisters* out);

// --- QSEED2-like scaler (5.16) -----------------------------------------------------------------------------------------------------
// phase_step = (src << 21) / dst in a 26-bit field; BadArgument when dst is 0 or src >= 32 * dst.
[[nodiscard]] Mdp5Error mdp5_phase_step(uint32_t src, uint32_t dst, uint32_t* step);

// --- SMP (5.16, 9.4) ---------------------------------------------------------------------------------------------------------------
struct Mdp5SmpPlane {
  uint8_t cpp;    // bytes per pixel of the plane as fetched
  uint8_t hsub;   // horizontal subsampling of the plane (1 for plane 0 and full-resolution planes)
};
class Mdp5Smp {
 public:
  static constexpr uint32_t kLines = 2;            // two lines of buffering
  static constexpr uint32_t kEntryBytes = 16;      // entries per MMB = mmb_size / 16
  static constexpr uint32_t kMaxPlanes = 3;

  Mdp5Smp(driver::IRegisterSpace& mdp, const Mdp5Config& config) : mdp_(mdp), config_(config) { reset(); }

  // Back to the configuration's state: only the reserved_state blocks are taken. Writes nothing (the firmware assigned those).
  void reset();
  // ceil(width * cpp / hsub * 2 / mmb_size) for one plane.
  uint32_t blocks_for(uint32_t width, const Mdp5SmpPlane& plane) const;
  // Assigns the blocks of every plane of `pipe` (client = clients[pipe] + plane), less the client's reserved blocks, writes the client
  // field of each MMB into SMP_ALLOC_W and SMP_ALLOC_R and the watermarks (unit = n * entries / 4; WM0..2 = 1, 2, 3 units, n = the blocks
  // assigned). A pipe that held blocks gives them back first. NoSpace leaves the pipe without blocks.
  [[nodiscard]] Mdp5Error assign(uint32_t pipe, ArrayView<const uint32_t> blocks_per_plane);
  // Clears the client field of the pipe's blocks and its watermarks.
  void release(uint32_t pipe);
  uint64_t free_blocks() const { return ~taken_ & pool_mask(); }
  uint64_t blocks_of_client(uint32_t client) const { return client < kMdp5SmpClients ? owned_[client] : 0; }
  uint32_t entries_per_block() const { return config_.smp.mmb_size / kEntryBytes; }

 private:
  uint64_t pool_mask() const { return config_.smp.mmb_count >= 64 ? ~0ull : (1ull << config_.smp.mmb_count) - 1; }
  void write_client(uint32_t mmb, uint32_t client);
  void write_watermarks(uint32_t pipe, uint32_t blocks);

  driver::IRegisterSpace& mdp_;
  const Mdp5Config& config_;
  uint64_t taken_ = 0;
  uint64_t owned_[kMdp5SmpClients] = {};
};

// --- CTL ---------------------------------------------------------------------------------------------------------------------------
class Mdp5Ctl {
 public:
  static constexpr uint32_t kFlushPollUs = 1000, kFlushTimeoutUs = 84'000;

  Mdp5Ctl(driver::IRegisterSpace& mdp, const Mdp5Config& config, uint32_t index, driver::ITimeSource& time)
      : mdp_(mdp), config_(config), index_(index), time_(time) {}
  bool present() const { return index_ < config_.ctl.count; }

  [[nodiscard]] Mdp5Error set_op(const Mdp5CtlOpSetup& setup);
  // LAYER[lm id] and LAYER_EXT[lm id] of the mixer instance `lm` (index into the configuration); a blend trigger becomes pending.
  [[nodiscard]] Mdp5Error stage(uint32_t lm, ArrayView<const Mdp5StagedPipe> pipes);
  // The mask actually written: cursor bits become the flush bits of the mixers this CTL staged when the SoC has no cursor flush bit,
  // the CTL bit is added while a blend trigger is pending, and the result is ANDed with flush_hw_mask. Store barrier before the write.
  uint32_t flush(uint32_t mask);
  // Polls CTL_FLUSH every 1 ms until the bits of `mask` read 0 (84 ms, then Timeout).
  [[nodiscard]] Mdp5Error wait_flush(uint32_t mask);
  // flush() then wait_flush() of what was written.
  [[nodiscard]] Mdp5Error commit(uint32_t mask) { return wait_flush(flush(mask)); }
  // CTL_START = 1: only for writeback, or command mode while the encoder is enabled (BadArgument otherwise).
  [[nodiscard]] Mdp5Error start(bool encoder_enabled);
  uint32_t base() const { return config_.ctl.base[index_]; }

 private:
  driver::IRegisterSpace& mdp_;
  const Mdp5Config& config_;
  uint32_t index_;
  driver::ITimeSource& time_;
  Mdp5CtlMode mode_ = Mdp5CtlMode::Video;
  uint32_t staged_lm_flush_ = 0;
  bool blend_pending_ = false;
};

// DISP_INTF_SEL: the 8-bit field of INTF `intf` (0..3) gets an mdp5_intf_type value.
[[nodiscard]] Mdp5Error mdp5_set_intf_select(driver::IRegisterSpace& mdp, const Mdp5Config& config, uint32_t intf, uint32_t type);

// --- LM ----------------------------------------------------------------------------------------------------------------------------
struct Mdp5StageBlend {
  uint8_t stage;          // mdp_mixer_stage_id 2..8 (STAGE0..6); the base stage is not blended
  uint16_t alpha;         // 16-bit plane alpha (0xffff opaque)
  PixelBlendMode mode;
  bool format_has_alpha;
};
class Mdp5Mixer {
 public:
  Mdp5Mixer(driver::IRegisterSpace& mdp, const Mdp5Config& config, uint32_t lm) : mdp_(mdp), config_(config), lm_(lm) {}
  bool present() const { return lm_ < config_.lm.count; }
  // LM_OUT_SIZE (the caller halves the width when two mixers drive one display); BadArgument beyond max_width / max_height.
  [[nodiscard]] Mdp5Error set_out_size(uint32_t width, uint32_t height);
  // OP_MODE, FG_ALPHA = fg >> 8, BG_ALPHA = bg >> 8 per stage (12.3), then BLEND_COLOR_OUT: STAGEn_FG_ALPHA for stages blended with
  // the pixel alpha, SPLIT_LEFT_RIGHT for the right mixer of a pair.
  [[nodiscard]] Mdp5Error set_blend(ArrayView<const Mdp5StageBlend> stages, bool right_of_pair);
  void set_border_color(uint32_t color0, uint32_t color1);
  uint32_t flush_bit() const { return present() ? mdp5_lm_flush(static_cast<uint32_t>(config_.lm.instances[lm_].id)) : 0; }

 private:
  uint32_t reg(uint32_t offset) const { return config_.lm.base[lm_] + offset; }
  driver::IRegisterSpace& mdp_;
  const Mdp5Config& config_;
  uint32_t lm_;
};

// --- INTF --------------------------------------------------------------------------------------------------------------------------
enum class Mdp5IntfKind : uint8_t { Dsi, Hdmi, Edp, Lcdc };
struct Mdp5IntfTimingRegisters {
  uint32_t hsync_ctl, vsync_period, vsync_len, display_v_start, display_v_end, display_hctl, polarity_ctl, panel_format;
};
// The formulas of 5.16 (eDP adjustments, DSI active-high syncs, PANEL_FORMAT 0x2100 | bpc code). BadArgument for a mode whose
// syncs are out of order, bpc other than 4/5/6/8 or a value that does not fit its field.
[[nodiscard]] Mdp5Error mdp5_intf_timing(const DisplayMode& mode, Mdp5IntfKind kind, uint32_t bpc, Mdp5IntfTimingRegisters* out);

class Mdp5Intf {
 public:
  Mdp5Intf(driver::IRegisterSpace& mdp, const Mdp5Config& config, uint32_t intf, driver::ITimeSource& time)
      : mdp_(mdp), config_(config), intf_(intf), time_(time) {}
  bool present() const { return intf_ < config_.intf.count && config_.intf.base[intf_] != 0; }
  // The timing registers, ACTIVE_* = 0, BORDER_COLOR = 0, UNDERFLOW_COLOR = 0xff, HSYNC_SKEW = 0, FRAME_LINE_COUNT_EN = 3.
  [[nodiscard]] Mdp5Error program(const Mdp5IntfTimingRegisters& timing);
  // TIMING_ENGINE_EN = 1, then the CTL flush of its timing bit.
  [[nodiscard]] Mdp5Error enable(Mdp5Ctl& ctl);
  // TIMING_ENGINE_EN = 0, flush, wait one frame (`frame_us`, at least 1 µs).
  [[nodiscard]] Mdp5Error disable(Mdp5Ctl& ctl, uint32_t frame_us);

 private:
  uint32_t reg(uint32_t offset) const { return config_.intf.base[intf_] + offset; }
  driver::IRegisterSpace& mdp_;
  const Mdp5Config& config_;
  uint32_t intf_;
  driver::ITimeSource& time_;
};

// The command-mode tear check of PINGPONG `pp` (5.16, values of 5.10): AUTOREFRESH = 0, then TearCheck::program (TEAR_CHECK_EN = 1).
[[nodiscard]] Mdp5Error mdp5_program_tear_check(driver::IRegisterSpace& mdp, const Mdp5Config& config, uint32_t pp, uint32_t vdisplay,
                                                uint32_t vtotal, uint32_t refresh_hz, uint32_t vsync_hz = kVsyncClockHz);

// --- interrupts (14.3) -------------------------------------------------------------------------------------------------------------
class Mdp5Interrupts {
 public:
  Mdp5Interrupts(driver::IRegisterSpace& mdp, const Mdp5Config& config) : mdp_(mdp), base_(config.mdp_base) {}
  // CLEAR = ~0, EN = 0.
  void reset();
  // Writes the bits' CLEAR first, then sets them in EN (5.16).
  void enable(uint32_t bits);
  void disable(uint32_t bits);
  // The routine: STATUS & EN, cleared; 0 when nothing of ours is pending.
  uint32_t handle();
  uint32_t enabled() const { return enabled_; }

 private:
  driver::IRegisterSpace& mdp_;
  uint32_t base_;
  uint32_t enabled_ = 0;
};
// The vsync / underrun bits of INTF n, the done / read-pointer bits of PINGPONG n, WB n done (companion bitset MDP5_IRQ); 0 out of range.
uint32_t mdp5_irq_intf_vsync(uint32_t intf);
uint32_t mdp5_irq_intf_underrun(uint32_t intf);
uint32_t mdp5_irq_pp_done(uint32_t pp);
uint32_t mdp5_irq_pp_rd_ptr(uint32_t pp);
uint32_t mdp5_irq_wb_done(uint32_t wb);

// --- the bring-up of 7.3 -----------------------------------------------------------------------------------------------------------
struct Mdp5Platform {
  bool (*attach_iommu)(void* context) = nullptr;   // 7.3 step 5; null when the platform attaches nothing
  void (*detach_iommu)(void* context) = nullptr;
  void* iommu_context = nullptr;
};

class Mdp5Core {
 public:
  static constexpr uint32_t kMaxClocks = 8;
  static constexpr uint32_t kSplashWaitUs = 16'000;

  // `device`: the MDP5 node (its clocks `bus`, `iface`, `core`, `vsync`, `lut`).
  Mdp5Core(driver::IRegisterSpace& mdp, driver::IResourceControl& resources, const driver::PlatformDevice& device, driver::ITimeSource& time)
      : mdp_(mdp), resources_(resources), device_(device), time_(time) {}
  ~Mdp5Core() { shut_down(); }
  Mdp5Core(const Mdp5Core&) = delete;
  Mdp5Core& operator=(const Mdp5Core&) = delete;

  // 7.3 in order; on failure everything it turned on is off again.
  [[nodiscard]] Mdp5Error bring_up(const Mdp5Platform& platform);
  void shut_down();
  // Interrupts off and the clocks off; resume turns them on again and re-initialises the interrupts (SMP assignments survive in the
  // shadow and are written again by the next assign).
  void suspend();
  [[nodiscard]] Mdp5Error resume();

  bool running() const { return running_; }
  bool suspended() const { return suspended_; }
  const Mdp5Config* config() const { return config_; }
  uint32_t hw_version() const { return version_; }
  Mdp5Smp* smp() { return smp_.has_value() ? &*smp_ : nullptr; }
  Mdp5Interrupts* interrupts() { return interrupts_.has_value() ? &*interrupts_ : nullptr; }
  driver::ResourceStatus clock_status() const { return clock_status_; }
  uint32_t unsupported_clocks() const { return unsupported_; }
  uint32_t splash_intfs_stopped() const { return splash_stopped_; }

 private:
  [[nodiscard]] Mdp5Error clocks_on();
  void clocks_off();
  Mdp5Error fail(Mdp5Error error);

  driver::IRegisterSpace& mdp_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  driver::ITimeSource& time_;
  Mdp5Platform platform_{};
  const Mdp5Config* config_ = nullptr;
  Optional<Mdp5Smp> smp_;
  Optional<Mdp5Interrupts> interrupts_;
  driver::ResourceStatus clock_status_ = driver::ResourceStatus::Ok;
  uint32_t version_ = 0, unsupported_ = 0, splash_stopped_ = 0;
  uint8_t clocks_switched_[kMaxClocks] = {};
  bool running_ = false, suspended_ = false, iommu_attached_ = false;
};

}  // namespace hardware::qcom_display
