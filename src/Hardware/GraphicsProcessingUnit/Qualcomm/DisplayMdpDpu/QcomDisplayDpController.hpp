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

// The DisplayPort / eDP controller's bring-up, hot plug and interrupts (docs/Hardware/Qualcomm/DisplayMdpDpu.md 7.9, 12.7.1, 14.4;
// DpRegisters companion): the controller instances of 7.9, the AHB software reset and HW_VERSION, the HPD block (reference timer,
// enable, interrupt mask, state, events and their acknowledge), and the controller interrupts INTR_STATUS / INTR_STATUS2 in their
// status / acknowledge / mask triplets plus the PSR register INTR_STATUS4 with its own INTR_MASK4.
//
// Register spaces as the device tree gives them: `ahb` (INTR_*, SW_RESET, HW_VERSION) and `aux` (the HPD and AUX registers).
//
// Concurrency: handle_interrupt() may run in the interrupt routine: it reads and acknowledges the status registers and publishes what
// it saw through atomics (counters, an OR of the AUX status bits, an OR of HPD and PSR events). The thread that owns the controller
// (the display path, serialized) does everything else; it reads the events with the take_*() calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::qcom_display {

// One row of the DisplayPort controller list of 7.9: the `ahb` region start of each controller; the first match is its index.
struct DpControllerConfig {
  const char* name;
  uint64_t io_start[4];
  uint8_t io_count;
  bool wide_bus;
  uint8_t edp_mask;   // bit i: the table marks controller i as eDP (the device tree's `qcom,*-edp` compatible decides on others)
};
// "sdm845", "sc7180", "sm8350", "sc7280", "sc8180x", "sc8280xp-mdss0", "sc8280xp-mdss1", "x1e80100", "sm8650", "sa8775p-mdss0",
// "sa8775p-mdss1", "glymur" (case ignored).
const DpControllerConfig* find_dp_controller_config(StringView name);
int32_t dp_controller_index(const DpControllerConfig& config, uint64_t base);

// The controller's register regions (main document section 4.1 table): five or more device-tree regions `ahb`, `aux`, `link`, `p0`
// and optional `p1`..`p3`, or one region split at the default offsets AHB 0x0 (0x200), AUX 0x200 (0x200), LINK 0x400 (0xc00), P0
// 0x1000 (0x400).
struct DpRegion {
  uint64_t base = 0, size = 0;
};
struct DpRegions {
  DpRegion ahb, aux, link;
  DpRegion stream[4];   // p0 .. p3; size 0 when absent
  uint8_t streams = 0;
};
// `regions` in device-tree order. False for two or three regions, for an empty region, for a single region shorter than 0x1400, or
// for more than seven.
[[nodiscard]] bool split_dp_regions(ArrayView<const DpRegion> regions, DpRegions* out);

enum class DpHpdState : uint8_t { Disconnected, Pending, Connected, Other };

// HPD events of HPD_INT_STATUS [3:0] (14.4).
namespace dp_hpd_event {
inline constexpr uint32_t kPlug = 1u << 0, kIrqHpd = 1u << 1, kReplug = 1u << 2, kUnplug = 1u << 3, kAll = 0xf;
}
// The AUX status bits of INTR_STATUS (the status position of each triplet).
namespace dp_aux_status {
inline constexpr uint32_t kDone = 1u << 3, kWrongAddr = 1u << 6, kTimeout = 1u << 9, kNackDefer = 1u << 12, kWrongDataCount = 1u << 15,
                          kI2cNack = 1u << 18, kI2cDefer = 1u << 21, kPllUnlocked = 1u << 24, kAuxError = 1u << 27;
inline constexpr uint32_t kAll = kDone | kWrongAddr | kTimeout | kNackDefer | kWrongDataCount | kI2cNack | kI2cDefer | kPllUnlocked | kAuxError;
}
// INTR_STATUS2 sources.
namespace dp_ctrl_status {
inline constexpr uint32_t kReadyForVideo = 1u << 0, kIdlePatternSent = 1u << 3, kFrameEnd = 1u << 6, kCrcUpdated = 1u << 9;
inline constexpr uint32_t kAll = kReadyForVideo | kIdlePatternSent | kFrameEnd | kCrcUpdated;
}
// INTR_STATUS4 (PSR) status bits; their enables are INTR_MASK4 bits 0..4 in the same order.
namespace dp_psr_status {
inline constexpr uint32_t kUpdate = 1u << 0, kCapture = 1u << 2, kExit = 1u << 4, kUpdateError = 1u << 6, kWakeError = 1u << 8;
inline constexpr uint32_t kAll = kUpdate | kCapture | kExit | kUpdateError | kWakeError;
}

class DpController {
 public:
  static constexpr uint32_t kResetHoldUs = 1'000;   // 12.7.1 step 1
  static constexpr uint32_t kDead = 0xffffffffu;    // what a register reads when the controller is unclocked or gone

  // `edp`: an eDP controller (no HPD programming; 12.7.1 step 2 is "DP, not eDP").
  DpController(driver::IRegisterSpace& ahb, driver::IRegisterSpace& aux, driver::ITimeSource& time, bool edp)
      : ahb_(ahb), aux_(aux), time_(time), edp_(edp) {}

  bool edp() const { return edp_; }

  // 12.7.1 step 1: SW_RESET = 1, 1 ms, 0; then HW_VERSION (0 when the controller reads all ones).
  uint32_t reset();
  uint32_t hw_version() const { return hw_version_; }

  // 12.7.1 step 2 (DP only; on eDP these do nothing): reference timer on, HPD_EN, and the four HPD interrupts unmasked.
  void enable_hpd();
  // The reverse: interrupts masked, the reference timer off, HPD_CTRL = 0.
  void disable_hpd();
  // HPD_INT_STATUS [31:29]: 0 disconnected, 1 pending (0x20000000), 2 connected (0x40000000), anything else Other. An eDP
  // controller always answers Connected (the panel is wired).
  DpHpdState hpd_state();

  // 12.7.1 step 3: every INTR_STATUS source but HPD, every INTR_STATUS2 source; `psr` also the five PSR interrupts of INTR_MASK4.
  void enable_interrupts(bool psr);
  // INTR_STATUS, INTR_STATUS2 and INTR_MASK4 = 0.
  void disable_interrupts();

  // The interrupt routine: HPD events (acknowledged through HPD_INT_ACK, only unmasked ones reported), INTR_STATUS (AUX bits and
  // PLL_UNLOCKED), INTR_STATUS2 and INTR_STATUS4, each acknowledged with the enables kept. True when anything was this controller's.
  bool handle_interrupt();

  // What the interrupt routine saw since the last call (and the count of AUX interrupts, for waits).
  uint32_t take_hpd_events() { return __atomic_exchange_n(&hpd_events_, 0u, __ATOMIC_ACQ_REL); }
  uint32_t take_aux_status() { return __atomic_exchange_n(&aux_status_, 0u, __ATOMIC_ACQ_REL); }
  uint32_t take_psr_events() { return __atomic_exchange_n(&psr_events_, 0u, __ATOMIC_ACQ_REL); }
  uint32_t aux_interrupts() const { return __atomic_load_n(&aux_count_, __ATOMIC_ACQUIRE); }
  uint32_t ready_for_video_count() const { return __atomic_load_n(&ready_for_video_, __ATOMIC_ACQUIRE); }
  uint32_t idle_pattern_count() const { return __atomic_load_n(&idle_pattern_, __ATOMIC_ACQUIRE); }
  uint32_t frame_end_count() const { return __atomic_load_n(&frame_end_, __ATOMIC_ACQUIRE); }
  uint32_t crc_updated_count() const { return __atomic_load_n(&crc_updated_, __ATOMIC_ACQUIRE); }
  uint32_t pll_unlocked_count() const { return __atomic_load_n(&pll_unlocked_, __ATOMIC_ACQUIRE); }
  // The controller read all ones in an interrupt routine (unclocked or removed).
  bool gone() const { return __atomic_load_n(&gone_, __ATOMIC_ACQUIRE) != 0; }

  driver::IRegisterSpace& aux_space() { return aux_; }

 private:
  driver::IRegisterSpace& ahb_;
  driver::IRegisterSpace& aux_;
  driver::ITimeSource& time_;
  bool edp_;
  uint32_t hw_version_ = 0;
  // Shared with the interrupt routine.
  uint32_t mask1_ = 0, mask2_ = 0;
  uint32_t hpd_events_ = 0, aux_status_ = 0, psr_events_ = 0;
  uint32_t aux_count_ = 0, ready_for_video_ = 0, idle_pattern_ = 0, frame_end_ = 0, crc_updated_ = 0, pll_unlocked_ = 0;
  uint32_t gone_ = 0;
};

}  // namespace hardware::qcom_display
