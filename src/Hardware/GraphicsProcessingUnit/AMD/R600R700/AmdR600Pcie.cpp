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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Pcie.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"

namespace hardware::amd_r600 {
namespace {

namespace lw {
constexpr uint32_t kWidth = r6::kPcieLcLinkWidthCntl_LcLinkWidthMask.mask();
constexpr uint32_t kArcEscape = r6::kPcieLcLinkWidthCntl_LcReconfigArcMissingEscape.mask();
constexpr uint32_t kReconfigNow = r6::kPcieLcLinkWidthCntl_LcReconfigNow.mask();
constexpr uint32_t kRenegotiationSupport = r6::kPcieLcLinkWidthCntl_LcRenegotiationSupport.mask();
constexpr uint32_t kRenegotiateEn = r6::kPcieLcLinkWidthCntl_LcRenegotiateEn.mask();
constexpr uint32_t kUpconfigureSupport = r6::kPcieLcLinkWidthCntl_LcUpconfigureSupport.mask();
constexpr uint32_t kUpconfigureDis = r6::kPcieLcLinkWidthCntl_LcUpconfigureDis.mask();
}  // namespace lw
namespace sp {
constexpr uint32_t kGen2Strap = r6::kPcieLcSpeedCntl_LcGen2EnStrap.mask();
constexpr uint32_t kOverrideEn = r6::kPcieLcSpeedCntl_LcTargetLinkSpeedOverrideEn.mask();
constexpr uint32_t kForceEn = r6::kPcieLcSpeedCntl_LcForceEnHwSpeedChange.mask();
constexpr uint32_t kForceDis = r6::kPcieLcSpeedCntl_LcForceDisHwSpeedChange.mask();
constexpr uint32_t kCurrentRate = r6::kPcieLcSpeedCntl_LcCurrentDataRate.mask();
constexpr uint32_t kClrFailed = r6::kPcieLcSpeedCntl_LcClrFailedSpdChangeCnt.mask();
constexpr uint32_t kEverSentGen2 = r6::kPcieLcSpeedCntl_LcOtherSideEverSentGen2.mask();
constexpr uint32_t kSupportsGen2 = r6::kPcieLcSpeedCntl_LcOtherSideSupportsGen2.mask();
}  // namespace sp

constexpr uint8_t kLaneCounts[7] = {0, 1, 2, 4, 8, 12, 16};

bool rv6x5(const AmdR600Chip& chip) { return chip.is(Family::RV670) || chip.is(Family::RV620) || chip.is(Family::RV635); }

bool eligible(const AmdR600Chip& chip, const AmdR600PcieBus& bus) {
  return !chip.igp() && chip.pcie() && !chip.dual_gpu_board() && bus.supports_5gt;
}

// Step 1: renegotiate at the current width, or forbid up-configuration.
void step1(AmdR600Mmio& mmio, bool r7xx) {
  uint32_t v = mmio.pcie_port_read(r6::kPcieLcLinkWidthCntl);
  v &= ~lw::kUpconfigureDis;
  if (v & lw::kRenegotiationSupport) {
    const uint32_t current = r6::kPcieLcLinkWidthCntl_LcLinkWidthRdMask.take(v);
    v = (v & ~(lw::kWidth | lw::kArcEscape)) | r6::kPcieLcLinkWidthCntl_LcLinkWidthMask.place(current) | lw::kReconfigNow |
        lw::kRenegotiateEn | (r7xx ? lw::kUpconfigureSupport : 0);
  } else {
    v |= lw::kUpconfigureDis;
  }
  mmio.pcie_port_write(r6::kPcieLcLinkWidthCntl, v);
}

void forbid_upconfigure(AmdR600Mmio& mmio) {
  (void)mmio.pcie_port_update(r6::kPcieLcLinkWidthCntl, lw::kUpconfigureDis, lw::kUpconfigureDis);
}

// Steps 5 and 6: 0x541C |= 8; Link Control 2 target speed = 5 GT/s through the configuration mirror (16-bit access).
void request_target_speed(AmdR600Mmio& mmio) {
  mmio.set_bits(kGen2ExtraRegister, 0x8);
  mmio.write(r6::kMmCfgregsCntl, r6::kMmCfgregsCntl_MmWrToCfgEn.mask());
  const uint32_t link = static_cast<uint32_t>(mmio.space().read(kLinkCntl2Mirror, 2));
  mmio.space().write(kLinkCntl2Mirror, 2, (link & ~r6::kLinkCntl2_TargetLinkSpeedMask.mask()) | kTargetLinkSpeed5Gt);
  mmio.write(r6::kMmCfgregsCntl, 0);
}

}  // namespace

const char* gen2_result_name(AmdR600Gen2Result result) {
  switch (result) {
    case AmdR600Gen2Result::Switched: return "switched to 5 GT/s";
    case AmdR600Gen2Result::Skipped: return "not eligible";
    case AmdR600Gen2Result::AlreadyGen2: return "already at gen 2";
    case AmdR600Gen2Result::OtherSideNoGen2: return "upstream port without gen 2";
    case AmdR600Gen2Result::Deemphasis: return "selectable de-emphasis: left at gen 1";
  }
  return "unknown";
}

AmdR600Gen2Result enable_pcie_gen2(AmdR600Mmio& mmio, const AmdR600PcieBus& bus) {
  const AmdR600Chip& chip = mmio.chip();
  if (!eligible(chip, bus)) return AmdR600Gen2Result::Skipped;
  if (chip.r7xx()) {
    step1(mmio, true);
    uint32_t speed = mmio.pcie_port_read(r6::kPcieLcSpeedCntl);
    if ((speed & sp::kEverSentGen2) == 0 || (speed & sp::kSupportsGen2) == 0) {
      forbid_upconfigure(mmio);
      return AmdR600Gen2Result::OtherSideNoGen2;
    }
    request_target_speed(mmio);
    speed = mmio.pcie_port_read(r6::kPcieLcSpeedCntl) & ~sp::kOverrideEn;
    mmio.pcie_port_write(r6::kPcieLcSpeedCntl, speed);
    mmio.pcie_port_write(r6::kPcieLcSpeedCntl, speed | sp::kClrFailed);   // pulsed as two writes
    mmio.pcie_port_write(r6::kPcieLcSpeedCntl, speed & ~sp::kClrFailed);
    (void)mmio.pcie_port_update(r6::kPcieLcSpeedCntl, sp::kGen2Strap, sp::kGen2Strap);
    return AmdR600Gen2Result::Switched;
  }
  if (chip.family() <= Family::R600) return AmdR600Gen2Result::Skipped;
  if (mmio.pcie_port_read(r6::kPcieLcSpeedCntl) & sp::kCurrentRate) return AmdR600Gen2Result::AlreadyGen2;
  const bool special = rv6x5(chip);
  if (special) step1(mmio, false);                                                  // step 1
  uint32_t speed = mmio.pcie_port_read(r6::kPcieLcSpeedCntl);                       // step 2
  if ((speed & sp::kEverSentGen2) == 0 || (speed & sp::kSupportsGen2) == 0) {
    forbid_upconfigure(mmio);
    return AmdR600Gen2Result::OtherSideNoGen2;
  }
  if (special) {                                                                    // step 3
    mmio.write(r6::kMmCfgregsCntl, 0x8);
    const uint32_t link = mmio.read(kLinkCntl2Mirror);
    mmio.write(r6::kMmCfgregsCntl, 0);
    if (link & r6::kLinkCntl2_SelectableDeemphasis.mask()) return AmdR600Gen2Result::Deemphasis;
  }
  speed = (speed & ~(r6::kPcieLcSpeedCntl_LcSpeedChangeAttemptsAllowedMask.mask() | r6::kPcieLcSpeedCntl_LcVoltageTimerSelMask.mask() |
                     sp::kForceDis)) |
          r6::kPcieLcSpeedCntl_LcSpeedChangeAttemptsAllowedMask.place(3) | sp::kForceEn;  // step 4
  mmio.pcie_port_write(r6::kPcieLcSpeedCntl, speed);
  request_target_speed(mmio);                                                       // steps 5 and 6
  if (special) {                                                                    // step 7
    (void)mmio.pcie_port_update(r6::kPcieLcTrainingCntl, r6::kPcieLcTrainingCntl_LcPoint_7PlusEn.mask(), 0);
  } else {
    (void)mmio.pcie_port_update(r6::kPcieLcSpeedCntl, sp::kOverrideEn, 0);
  }
  (void)mmio.pcie_port_update(r6::kPcieLcSpeedCntl, sp::kGen2Strap, sp::kGen2Strap);   // step 8
  return AmdR600Gen2Result::Switched;
}

bool lane_code(uint32_t lanes, uint32_t* code) {
  for (uint32_t i = 0; i < 7; ++i) {
    if (kLaneCounts[i] == lanes) {
      *code = i;
      return true;
    }
  }
  return false;
}

uint32_t pcie_lanes(AmdR600Mmio& mmio) {
  const uint32_t code = r6::kPcieLcLinkWidthCntl_LcLinkWidthRdMask.take(mmio.pcie_port_read(r6::kPcieLcLinkWidthCntl));
  return code < 7 ? kLaneCounts[code] : 0;
}

AmdR600LaneResult set_pcie_lanes(AmdR600Mmio& mmio, uint32_t lanes) {
  const AmdR600Chip& chip = mmio.chip();
  if (chip.igp() || chip.dual_gpu_board() || !chip.pcie()) return AmdR600LaneResult::Skipped;
  uint32_t code = 0;
  if (!lane_code(lanes, &code)) [[unlikely]] return AmdR600LaneResult::BadCount;
  uint32_t v = mmio.pcie_port_read(r6::kPcieLcLinkWidthCntl);
  v &= ~(lw::kWidth | lw::kReconfigNow | lw::kRenegotiateEn | lw::kArcEscape | lw::kUpconfigureDis);
  v |= r6::kPcieLcLinkWidthCntl_LcLinkWidthMask.place(code) | lw::kReconfigNow | lw::kArcEscape;
  mmio.pcie_port_write(r6::kPcieLcLinkWidthCntl, v);
  return AmdR600LaneResult::Changed;
}

}  // namespace hardware::amd_r600
