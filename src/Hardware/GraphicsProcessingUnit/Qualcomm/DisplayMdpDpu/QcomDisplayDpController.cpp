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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpController.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

namespace r = dp_reg::dp_controller;

constexpr DpControllerConfig kConfigs[] = {
    {"sdm845", {0xae90000}, 1, false, 0},
    {"sc7180", {0xae90000}, 1, true, 0},
    {"sm8350", {0xae90000}, 1, true, 0},
    {"sc7280", {0xae90000, 0xaea0000}, 2, true, 0b10},
    {"sc8180x", {0xae90000, 0xae98000, 0xae9a000}, 3, true, 0b100},
    {"sc8280xp-mdss0", {0xae90000, 0xae98000, 0xae9a000, 0xaea0000}, 4, true, 0},
    {"sc8280xp-mdss1", {0x22090000, 0x22098000, 0x2209a000, 0x220a0000}, 4, true, 0},
    {"x1e80100", {0xae90000, 0xae98000, 0xae9a000, 0xaea0000}, 4, true, 0},
    {"sm8650", {0xaf54000}, 1, true, 0},
    {"sa8775p-mdss0", {0xaf54000, 0xaf5c000}, 2, true, 0},
    {"sa8775p-mdss1", {0x22154000, 0x2215c000}, 2, true, 0},
    {"glymur", {0xaf54000, 0xaf5c000, 0xaf64000, 0xaf6c000}, 4, true, 0},
};

// The triplet layout of 12.7.1 step 3: status at b, acknowledge at b << 1, mask at b << 2.
constexpr uint32_t kStatus1Sources = dp_aux_status::kAll;   // every INTR_STATUS source but HPD (bit 0)
static_assert((kStatus1Sources & r::kDpIntrHpd) == 0);
constexpr uint32_t kStatus2Sources = dp_ctrl_status::kAll;

static_assert(dp_aux_status::kDone == r::kDpIntrAuxXferDone && dp_aux_status::kAuxError == r::kDpIntrAuxError &&
              dp_aux_status::kNackDefer == r::kDpIntrNackDefer && dp_aux_status::kI2cDefer == r::kDpIntrI2cDefer &&
              dp_aux_status::kPllUnlocked == r::kDpIntrPllUnlocked && dp_aux_status::kWrongDataCount == r::kDpIntrWrongDataCnt);
static_assert(dp_ctrl_status::kReadyForVideo == r::kDpIntrReadyForVideo && dp_ctrl_status::kCrcUpdated == r::kDpIntrCrcUpdated);
static_assert(dp_psr_status::kWakeError == r::kPsrWakeErrorInt && dp_psr_status::kCapture == r::kPsrCaptureInt);
static_assert(dp_hpd_event::kAll == (r::kDpDpHpdPlugIntMask | r::kDpDpIrqHpdIntMask | r::kDpDpHpdReplugIntMask | r::kDpDpHpdUnplugIntMask));

constexpr uint32_t kPsrMask4 = r::kPsrUpdateMask | r::kPsrCaptureMask | r::kPsrExitMask | r::kPsrUpdateErrorMask | r::kPsrWakeErrorMask;

}  // namespace

const DpControllerConfig* find_dp_controller_config(StringView name) {
  if (name.empty()) [[unlikely]] return nullptr;
  for (const DpControllerConfig& config : kConfigs) {
    if (name.equals_ignore_case(StringView(config.name))) return &config;
  }
  return nullptr;
}

int32_t dp_controller_index(const DpControllerConfig& config, uint64_t base) {
  for (uint32_t i = 0; i < config.io_count && i < 4; ++i) {
    if (config.io_start[i] == base) return static_cast<int32_t>(i);
  }
  return -1;
}

bool split_dp_regions(ArrayView<const DpRegion> regions, DpRegions* out) {
  namespace d = dp_reg::display;
  if (out == nullptr || regions.empty() || regions.size() == 2 || regions.size() == 3 || regions.size() > 7) [[unlikely]] return false;
  for (const DpRegion& region : regions) {
    if (region.size == 0 || region.base + region.size < region.base) [[unlikely]] return false;
  }
  DpRegions result{};
  if (regions.size() == 1) {
    const DpRegion& one = regions[0];
    if (one.size < uint64_t{d::kDpDefaultP0Offset} + d::kDpDefaultP0Size) [[unlikely]] return false;
    result.ahb = {one.base + d::kDpDefaultAhbOffset, d::kDpDefaultAhbSize};
    result.aux = {one.base + d::kDpDefaultAuxOffset, d::kDpDefaultAuxSize};
    result.link = {one.base + d::kDpDefaultLinkOffset, d::kDpDefaultLinkSize};
    result.stream[0] = {one.base + d::kDpDefaultP0Offset, d::kDpDefaultP0Size};
    result.streams = 1;
  } else {
    result.ahb = regions[0];
    result.aux = regions[1];
    result.link = regions[2];
    for (uint64_t i = 3; i < regions.size(); ++i) result.stream[i - 3] = regions[i];
    result.streams = static_cast<uint8_t>(regions.size() - 3);
  }
  *out = result;
  return true;
}

uint32_t DpController::reset() {
  ahb_.write32(r::kRegDpSwReset, r::kDpSwReset);
  io_store_barrier();
  time_.delay_us(kResetHoldUs);
  ahb_.write32(r::kRegDpSwReset, 0);
  io_store_barrier();
  const uint32_t version = ahb_.read32(r::kRegDpHwVersion);
  hw_version_ = version == kDead ? 0 : version;
  return hw_version_;
}

void DpController::enable_hpd() {
  if (edp_) return;
  aux_.write32(r::kRegDpDpHpdReftimer, aux_.read32(r::kRegDpDpHpdReftimer) | r::kDpDpHpdReftimerEnable);
  aux_.write32(r::kRegDpDpHpdCtrl, r::kDpDpHpdCtrlHpdEn);
  aux_.write32(r::kRegDpDpHpdIntMask, dp_hpd_event::kAll);
}

void DpController::disable_hpd() {
  if (edp_) return;
  aux_.write32(r::kRegDpDpHpdIntMask, 0);
  aux_.write32(r::kRegDpDpHpdReftimer, aux_.read32(r::kRegDpDpHpdReftimer) & ~r::kDpDpHpdReftimerEnable);
  aux_.write32(r::kRegDpDpHpdCtrl, 0);
}

DpHpdState DpController::hpd_state() {
  if (edp_) return DpHpdState::Connected;
  const uint32_t status = aux_.read32(r::kRegDpDpHpdIntStatus);
  if (status == kDead) [[unlikely]] return DpHpdState::Other;
  switch ((status >> r::kDpDpHpdStateStatusBitsShift) & r::kDpDpHpdStateStatusBitsMask) {
    case 0: return DpHpdState::Disconnected;
    case 1: return DpHpdState::Pending;
    case 2: return DpHpdState::Connected;
    default: return DpHpdState::Other;
  }
}

void DpController::enable_interrupts(bool psr) {
  const uint32_t mask1 = kStatus1Sources << 2, mask2 = kStatus2Sources << 2;
  __atomic_store_n(&mask1_, mask1, __ATOMIC_RELEASE);
  __atomic_store_n(&mask2_, mask2, __ATOMIC_RELEASE);
  ahb_.write32(r::kRegDpIntrStatus, mask1);
  ahb_.write32(r::kRegDpIntrStatus2, mask2);
  ahb_.write32(r::kRegDpIntrMask4, psr ? kPsrMask4 : 0u);
}

void DpController::disable_interrupts() {
  __atomic_store_n(&mask1_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&mask2_, 0u, __ATOMIC_RELEASE);
  ahb_.write32(r::kRegDpIntrStatus, 0);
  ahb_.write32(r::kRegDpIntrStatus2, 0);
  ahb_.write32(r::kRegDpIntrMask4, 0);
}

bool DpController::handle_interrupt() {
  bool mine = false;
  if (!edp_) {
    const uint32_t hpd = aux_.read32(r::kRegDpDpHpdIntStatus);
    if (hpd == kDead) [[unlikely]] {
      __atomic_store_n(&gone_, 1u, __ATOMIC_RELEASE);
      return false;
    }
    const uint32_t events = hpd & dp_hpd_event::kAll;
    if (events != 0) {
      aux_.write32(r::kRegDpDpHpdIntAck, events);
      const uint32_t reported = events & aux_.read32(r::kRegDpDpHpdIntMask);
      if (reported != 0) __atomic_fetch_or(&hpd_events_, reported, __ATOMIC_ACQ_REL);
      mine = true;
    }
  }
  const uint32_t v1 = ahb_.read32(r::kRegDpIntrStatus);
  if (v1 == kDead) [[unlikely]] {
    __atomic_store_n(&gone_, 1u, __ATOMIC_RELEASE);
    return mine;
  }
  const uint32_t s1 = v1 & kStatus1Sources;
  if (s1 != 0) {
    ahb_.write32(r::kRegDpIntrStatus, (s1 << 1) | __atomic_load_n(&mask1_, __ATOMIC_ACQUIRE));
    const uint32_t aux_bits = s1 & ~dp_aux_status::kPllUnlocked;
    if (aux_bits != 0) {
      __atomic_fetch_or(&aux_status_, aux_bits, __ATOMIC_ACQ_REL);
      __atomic_fetch_add(&aux_count_, 1u, __ATOMIC_ACQ_REL);
    }
    if (s1 & dp_aux_status::kPllUnlocked) __atomic_fetch_add(&pll_unlocked_, 1u, __ATOMIC_ACQ_REL);
    mine = true;
  }
  // INTR_STATUS bit 0 (HPD) mirrors the HPD block, whose own status and acknowledge are used above; Linux never acknowledges it here.
  const uint32_t v2 = ahb_.read32(r::kRegDpIntrStatus2);
  const uint32_t s2 = v2 == kDead ? 0u : v2 & kStatus2Sources;
  if (s2 != 0) {
    ahb_.write32(r::kRegDpIntrStatus2, (s2 << 1) | __atomic_load_n(&mask2_, __ATOMIC_ACQUIRE));
    if (s2 & dp_ctrl_status::kReadyForVideo) __atomic_fetch_add(&ready_for_video_, 1u, __ATOMIC_ACQ_REL);
    if (s2 & dp_ctrl_status::kIdlePatternSent) __atomic_fetch_add(&idle_pattern_, 1u, __ATOMIC_ACQ_REL);
    if (s2 & dp_ctrl_status::kFrameEnd) __atomic_fetch_add(&frame_end_, 1u, __ATOMIC_ACQ_REL);
    if (s2 & dp_ctrl_status::kCrcUpdated) __atomic_fetch_add(&crc_updated_, 1u, __ATOMIC_ACQ_REL);
    mine = true;
  }
  const uint32_t v4 = ahb_.read32(r::kRegDpIntrStatus4);
  const uint32_t s4 = v4 == kDead ? 0u : v4 & dp_psr_status::kAll;
  if (s4 != 0) {
    ahb_.write32(r::kRegDpIntrStatus4, s4 << 1);
    __atomic_fetch_or(&psr_events_, s4, __ATOMIC_ACQ_REL);
    mine = true;
  }
  return mine;
}

}  // namespace hardware::qcom_display
