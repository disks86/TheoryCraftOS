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

// MDP4 (docs/Hardware/Qualcomm/DisplayMdpDpu.md 1.1, 5.17, 7.4, 10.4, 12.6, 14.3; the MDP4 part of the Mdp4Mdp5Registers companion):
//   Mdp4Core          the bring-up of 7.4 (clocks, version, CS controllers, port map, fetch configuration, mixer update method,
//                     op modes, timing engines off, 16 ms, IOMMU) and shut-down / suspend / resume;
//   Mdp4Overlay       the overlay mixers OVLP0..2: output size, per-stage blending, CO3, transparency;
//   mdp4_stage_pipe   LAYERMIXER_IN_CFG (pipe -> mixer stage), OVERLAY_FLUSH bits;
//   Mdp4Dma           the DMA_P / DMA_S / DMA_E output engines: CONFIG, size from the overlay, DMA_E quantisation, DISP_INTF_SEL;
//   Mdp4Timing        the LCDC, DTV and DSI timing engines;
//   Mdp4Lvds          the LVDS PLL (72 MHz entry) and PHY of 12.6;
//   Mdp4Interrupts    INTR_ENABLE / STATUS / CLEAR with the MDP4_IRQ bits.
// Concurrency as for MDP5 (QcomDisplayMdp5.hpp): the display path's lock; the interrupt routine touches only STATUS / CLEAR.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIntf.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4Mdp5Registers.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_display {

enum class Mdp4Error : uint8_t {
  None,
  BadArgument,   // a value outside its field, an unknown stage or engine
  Unsupported,   // an LVDS rate or bpp the document has no values for
  Timeout,       // the LVDS PLL did not lock
  DeviceGone,    // VERSION read all ones
  WrongVersion,  // major is not 4 or the revision is above 2
  Clock,         // a clock failed (not Unsupported), or revision 2 without `lut_clk`
  Iommu,         // the attach callback failed
  NotRunning,
};

// Pipe numbers (PIPE[] index): VG1 0, VG2 1, RGB1 2, RGB2 3, RGB3 4, VG3 5.
enum class Mdp4Pipe : uint8_t { Vg1 = 0, Vg2, Rgb1, Rgb2, Rgb3, Vg3 };
enum class Mdp4DmaId : uint8_t { P = 0, S, E };
// DISP_INTF_SEL codes.
enum class Mdp4Intf : uint8_t { LcdcDtv = 0, DsiVideo = 1, DsiCmd = 2, Ebi2Tv = 3 };

// --- LAYERMIXER_IN_CFG, OVERLAY_FLUSH ---------------------------------------------------------------------------------------------
// Puts `pipe` on stage `stage` (mdp_mixer_stage_id: 0 unused, 1 base, 2..5 STAGE0..3) of mixer 0 or 1, read-modify-write of the
// pipe's nibble. BadArgument for a mixer other than 0/1 or a stage above STAGE3.
[[nodiscard]] Mdp4Error mdp4_stage_pipe(driver::IRegisterSpace& mdp, Mdp4Pipe pipe, uint32_t mixer, uint32_t stage);
// OVERLAY_FLUSH bit of a pipe (VG1, VG2, RGB1, RGB2; 0 for the others) and of an overlay (0, 1; 0 for OVLP2).
uint32_t mdp4_pipe_flush(Mdp4Pipe pipe);
uint32_t mdp4_overlay_flush(uint32_t ovlp);
// OVERLAY_FLUSH = mask (10.4); register changes of the pipes and mixers in it are taken at the next vsync of their interface.
void mdp4_flush(driver::IRegisterSpace& mdp, uint32_t mask);

// --- overlay mixers (5.17) ---------------------------------------------------------------------------------------------------------
class Mdp4Overlay {
 public:
  static constexpr uint32_t kStages = 4;
  Mdp4Overlay(driver::IRegisterSpace& mdp, uint32_t ovlp) : mdp_(mdp), ovlp_(ovlp) {}
  bool present() const { return ovlp_ < 3; }
  // SIZE = width x height, BASE = 0, STRIDE = 0 and CFG = 1: the mixer's output goes to its DMA engine, not to memory.
  [[nodiscard]] Mdp4Error set_output(uint32_t width, uint32_t height);
  // Stage `stage` (mdp_mixer_stage_id 2..5): FG_ALPHA 0xff, BG_ALPHA 0, OP = FG_PIXEL | BG from FG pixel | BG_INV for a plane with alpha,
  // FG_CONST | BG_CONST otherwise; CO3 = 1; the four transparency registers 0.
  [[nodiscard]] Mdp4Error set_stage(uint32_t stage, bool has_alpha);
  uint32_t flush_bit() const { return mdp4_overlay_flush(ovlp_); }

 private:
  uint32_t base() const { return mdp_reg::mdp4::kOvlpInstances[ovlp_]; }
  driver::IRegisterSpace& mdp_;
  uint32_t ovlp_;
};

// --- DMA engines ------------------------------------------------------------------------------------------------------------------
struct Mdp4DmaConfig {
  uint8_t bpc = 8;            // 4, 5, 6 or 8 per component
  bool pack_align_msb = true;
  bool dither = false;        // DITHER_EN (shares bit 24 with DEFLKR_EN in the companion)
};
class Mdp4Dma {
 public:
  static constexpr uint32_t kPack = 0x21;   // CONFIG PACK: the RGB component order of every Linux encoder
  static constexpr uint32_t kQuantValue = 0x00ff0000;
  Mdp4Dma(driver::IRegisterSpace& mdp, Mdp4DmaId dma) : mdp_(mdp), dma_(dma) {}
  // CONFIG: R/G/B bpc codes, PACK, PACK_ALIGN_MSB, DITHER_EN. BadArgument for another bpc.
  [[nodiscard]] Mdp4Error set_config(const Mdp4DmaConfig& config);
  // The data comes from the overlay mixer: SRC_SIZE = width x height, SRC_BASE = 0, SRC_STRIDE = 0, DST_SIZE = 0; DMA_E also gets
  // DMA_E_QUANT(0..2) = 0x00ff0000.
  [[nodiscard]] Mdp4Error set_source_overlay(uint32_t width, uint32_t height);
  // DISP_INTF_SEL: the PRIM (DMA_P), SEC (DMA_S) or EXT (DMA_E) field; DSI video / command also select DSI_VIDEO / DSI_CMD.
  void select_interface(Mdp4Intf intf);
  uint32_t done_irq() const;

 private:
  uint32_t base() const { return mdp_reg::mdp4::kDmaInstances[static_cast<uint32_t>(dma_)]; }
  driver::IRegisterSpace& mdp_;
  Mdp4DmaId dma_;
};

// --- timing engines ---------------------------------------------------------------------------------------------------------------
enum class Mdp4TimingKind : uint8_t { Lcdc, Dtv, Dsi };
class Mdp4Timing {
 public:
  Mdp4Timing(driver::IRegisterSpace& mdp, Mdp4TimingKind kind) : mdp_(mdp), kind_(kind) {}
  // The video timing formulas (as MDP5 INTF, 5.16), polarity from the mode, BORDER 0, UNDERFLOW = ENABLE_RECOVERY | 0xff,
  // HSYNC_SKEW 0, ACTIVE_* 0. BadArgument for a mode whose syncs are out of order or do not fit.
  [[nodiscard]] Mdp4Error program(const DisplayMode& mode);
  void set_enabled(bool on);

 private:
  driver::IRegisterSpace& mdp_;
  Mdp4TimingKind kind_;
};

// --- LVDS (12.6) ------------------------------------------------------------------------------------------------------------------
class Mdp4Lvds {
 public:
  static constexpr uint64_t kPixelHz = 72'000'000;      // the only entry of the PLL table
  static constexpr uint32_t kLockPollUs = 1, kLockPolls = 1000;
  Mdp4Lvds(driver::IRegisterSpace& mdp, driver::ITimeSource& time) : mdp_(mdp), time_(time) {}
  // PHY reset (0x33, then 0), the PLL values, PLL_CTRL_0 = 1, poll PLL_LOCKED (1 µs, 1000 times; Timeout turns the PLL off again).
  [[nodiscard]] Mdp4Error pll_enable(uint64_t pixel_hz);
  void pll_disable();
  // Mux table of 12.6 for 18 or 24 bpp, CFG0 channel enables, INTF_CTL lane enables (+ MODE_SEL for one channel, RGB_OUT for 18 bpp,
  // CH_SWAP) and ENABLE, CFG2 = 0x30, 1 µs, then CFG0 SERIALIZATION_ENBLE. Unsupported for another bpp, BadArgument for 0 or > 2 channels.
  [[nodiscard]] Mdp4Error phy_enable(uint32_t bpp, uint32_t channels, bool swap);
  void phy_disable();

 private:
  driver::IRegisterSpace& mdp_;
  driver::ITimeSource& time_;
};

// --- interrupts (14.3) -------------------------------------------------------------------------------------------------------------
class Mdp4Interrupts {
 public:
  explicit Mdp4Interrupts(driver::IRegisterSpace& mdp) : mdp_(mdp) {}
  void reset();
  void enable(uint32_t bits);
  void disable(uint32_t bits);
  uint32_t handle();
  uint32_t enabled() const { return enabled_; }

 private:
  driver::IRegisterSpace& mdp_;
  uint32_t enabled_ = 0;
};

// --- the bring-up of 7.4 -----------------------------------------------------------------------------------------------------------
struct Mdp4Platform {
  uint64_t max_core_clk_hz = 0;   // the board's limit (1.1: APQ8064 266.667 MHz, MSM8960 / 8960AB / 8930 / 8x60 200 MHz); 0: keep the rate
  bool (*attach_iommu)(void* context) = nullptr;
  void (*detach_iommu)(void* context) = nullptr;
  void* iommu_context = nullptr;
};

class Mdp4Core {
 public:
  static constexpr uint32_t kMaxClocks = 8;
  static constexpr uint32_t kSplashWaitUs = 16'000;
  static constexpr uint64_t kFastFetchHz = 90'000'000;
  static constexpr StringView kCoreClock = "core_clk", kLutClock = "lut_clk";

  Mdp4Core(driver::IRegisterSpace& mdp, driver::IResourceControl& resources, const driver::PlatformDevice& device, driver::ITimeSource& time)
      : mdp_(mdp), resources_(resources), device_(device), time_(time) {}
  ~Mdp4Core() { shut_down(); }
  Mdp4Core(const Mdp4Core&) = delete;
  Mdp4Core& operator=(const Mdp4Core&) = delete;

  [[nodiscard]] Mdp4Error bring_up(const Mdp4Platform& platform);
  void shut_down();
  void suspend();
  [[nodiscard]] Mdp4Error resume();

  bool running() const { return running_; }
  bool suspended() const { return suspended_; }
  uint32_t revision() const { return revision_; }
  uint64_t core_clk_hz() const { return core_hz_; }
  Mdp4Interrupts* interrupts() { return interrupts_.has_value() ? &*interrupts_ : nullptr; }
  driver::ResourceStatus clock_status() const { return clock_status_; }
  uint32_t unsupported_clocks() const { return unsupported_; }

 private:
  // The node's clocks in order; `lut` selects whether `lut_clk` is among them (it is turned on once the revision is known).
  [[nodiscard]] Mdp4Error clocks_on(bool lut);
  [[nodiscard]] Mdp4Error core_rate();
  void clocks_off();
  Mdp4Error fail(Mdp4Error error);

  driver::IRegisterSpace& mdp_;
  driver::IResourceControl& resources_;
  const driver::PlatformDevice& device_;
  driver::ITimeSource& time_;
  Mdp4Platform platform_{};
  Optional<Mdp4Interrupts> interrupts_;
  driver::ResourceStatus clock_status_ = driver::ResourceStatus::Ok;
  uint64_t core_hz_ = 0;
  uint32_t version_ = 0, revision_ = 0, unsupported_ = 0;
  uint8_t clocks_switched_[kMaxClocks] = {};
  bool running_ = false, suspended_ = false, iommu_attached_ = false;
};

}  // namespace hardware::qcom_display
