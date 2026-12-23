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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRlc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

// CP_INT_CNTL_RING0 context busy and empty enables (bits 19 and 20, the same on both generations).
constexpr uint32_t kContextInterrupts = g6::kCpIntCntlRing2_CntxBusyIntEnable.mask() | g6::kCpIntCntlRing2_CntxEmptyIntEnable.mask();
static_assert(kContextInterrupts == (g7::kCpIntCntlRing0_CntxBusyIntEnable.mask() | g7::kCpIntCntlRing0_CntxEmptyIntEnable.mask()));
static_assert(g6::kCpIntCntlRing0 == g7::kCpIntCntlRing0 && g6::kGrbmSoftReset == g7::kGrbmSoftReset && g6::kRlcCntl == g7::kRlcCntl);
// GFX7 RLC_SERDES_NONCU_MASTER_BUSY: the SE masters (15:0), GC, TC0 and TC1.
constexpr uint32_t kNonCuBusy = g7::kRlcSerdesNoncuMasterBusy_SeMasterBusyMask | g7::kRlcSerdesNoncuMasterBusy_GcMasterBusy.mask() |
                                g7::kRlcSerdesNoncuMasterBusy_Tc0MasterBusy.mask() | g7::kRlcSerdesNoncuMasterBusy_Tc1MasterBusy.mask();
constexpr uint32_t kDdr3 = 0xB;
constexpr uint32_t kSettleUs = 50;

}  // namespace

const char* rlc_start_status_name(RlcStartStatus status) {
  switch (status) {
    case RlcStartStatus::Started: return "started";
    case RlcStartStatus::NoFirmware: return "no RLC firmware";
    case RlcStartStatus::BadSize: return "empty RLC firmware";
  }
  return "unknown";
}

bool rlc_load_balancing(Generation generation, uint32_t mc_seq_misc0) {
  return generation == Generation::Gfx6 && (mc_seq_misc0 >> 28) == kDdr3;
}

void AmdSiRlc::set_context_interrupts(bool enable) {
  (void)access_.update(g6::kCpIntCntlRing0, kContextInterrupts, enable ? kContextInterrupts : 0);
}

bool AmdSiRlc::running() { return (access_.read(g6::kRlcCntl) & g6::kRlcCntl_RlcEnable.mask()) != 0; }

RlcStopResult AmdSiRlc::stop() {
  RlcStopResult result;
  access_.write(g6::kRlcCntl, 0);
  set_context_interrupts(false);
  if (access_.generation() == Generation::Gfx6) {
    const bool busy0 = access_.wait(g6::kRlcSerdesMasterBusy0, 0xFFFFFFFFu, 0);
    const bool busy1 = access_.wait(g6::kRlcSerdesMasterBusy1, 0xFFFFFFFFu, 0);
    result.serdes_idle = busy0 & busy1;
    return result;
  }
  // GFX7: every SE and SH, then the non-CU masters with everything selected again.
  const ChipInfo& info = chip_info(chip_);
  {
    AmdSiRegisterAccess::GrbmSelection selection(access_, 0, 0);
    for (uint32_t se = 0; se < info.geometry.shader_engines; ++se) {
      for (uint32_t sh = 0; sh < info.geometry.shs_per_se; ++sh) {
        selection.select(se, sh);
        if (!access_.wait(g7::kRlcSerdesCuMasterBusy, 0xFFFFFFFFu, 0)) [[unlikely]] result.serdes_idle = false;
      }
    }
  }
  if (!access_.wait(g7::kRlcSerdesNoncuMasterBusy, kNonCuBusy, 0)) [[unlikely]] result.serdes_idle = false;
  // 7.7: directly after the stop, before the reset, clear CGCG_EN and CGLS_EN.
  (void)access_.update(g7::kRlcCgcgCglsCtrl, g7::kRlcCgcgCglsCtrl_CgcgEn.mask() | g7::kRlcCgcgCglsCtrl_CglsEn.mask(), 0);
  return result;
}

void AmdSiRlc::reset() {
  const uint32_t bit = g6::kGrbmSoftReset_SoftResetRlc.mask();
  (void)access_.update(g6::kGrbmSoftReset, bit, bit);
  access_.time().delay_us(kSettleUs);
  (void)access_.update(g6::kGrbmSoftReset, bit, 0);
  access_.time().delay_us(kSettleUs);
}

void AmdSiRlc::load_microcode(const AmdSiFirmwareImage& image) {
  const uint32_t words = image.word_count();
  if (access_.generation() == Generation::Gfx6) {
    // GFX6, both file formats: the address before every word.
    for (uint32_t i = 0; i < words; ++i) {
      access_.write(g6::kRlcUcodeAddr, i);
      access_.write(g6::kRlcUcodeData, image.word(i));
    }
    access_.write(g6::kRlcUcodeAddr, 0);
    return;
  }
  access_.write(g7::kRlcGpmUcodeAddr, 0);
  for (uint32_t i = 0; i < words; ++i) access_.write(g7::kRlcGpmUcodeData, image.word(i));
  access_.write(g7::kRlcGpmUcodeAddr, image.legacy() ? 0 : image.ucode_version());
}

RlcStartResult AmdSiRlc::start(const AmdSiFirmwareImage& image, uint32_t mc_seq_misc0, IAmdSiRlcGating* gating) {
  RlcStartResult result;
  if (!image.present() || image.kind() != FirmwareKind::Rlc) [[unlikely]] return result;
  if (image.word_count() == 0) [[unlikely]] {
    result.status = RlcStartStatus::BadSize;
    return result;
  }
  const bool gfx6 = access_.generation() == Generation::Gfx6;
  result.stop = stop();
  reset();
  if (gating != nullptr) gating->init_gating();
  if (gfx6) {
    access_.write(g6::kRlcRlBase, 0);
    access_.write(g6::kRlcRlSize, 0);
    access_.write(g6::kRlcLbCntl, 0);
    access_.write(g6::kRlcLbCntrMax, 0xFFFFFFFFu);
    access_.write(g6::kRlcLbCntrInit, 0);
    access_.write(g6::kRlcLbInitCuMask, 0xFFFFFFFFu);
    access_.write(g6::kRlcMcCntl, 0);
    access_.write(g6::kRlcUcodeCntl, 0);
  } else {
    access_.write(g7::kRlcLbCntrInit, 0);
    access_.write(g7::kRlcLbCntrMax, 0x00008000);
    {
      AmdSiRegisterAccess::GrbmSelection all(access_, AmdSiRegisterAccess::kAll, AmdSiRegisterAccess::kAll);
      access_.write(g7::kRlcLbInitCuMask, 0xFFFFFFFFu);
      access_.write(g7::kRlcLbParams, 0x00600408);
      access_.write(g7::kRlcLbCntl, 0x80000004);
    }
    access_.write(g7::kRlcMcCntl, 0);
    access_.write(g7::kRlcUcodeCntl, 0);
  }
  load_microcode(image);
  result.words = image.word_count();
  // Step 6.
  result.load_balancing = rlc_load_balancing(access_.generation(), mc_seq_misc0);
  if (gfx6) {
    const uint32_t enable = g6::kRlcLbCntl_LoadBalanceEnable.mask();
    (void)access_.update(g6::kRlcLbCntl, enable, result.load_balancing ? enable : 0);
    if (!result.load_balancing) {
      AmdSiRegisterAccess::GrbmSelection all(access_, AmdSiRegisterAccess::kAll, AmdSiRegisterAccess::kAll);
      access_.write(g6::kSpiLbCuMask, 0x00FF);
    }
  } else {
    (void)access_.update(g7::kRlcLbCntl, g7::kRlcLbCntl_LoadBalanceEnable.mask(), 0);
    if (chip_ == Chip::Bonaire) access_.write(g7::kRlcDriverDmaStatus, 0);
  }
  // Step 7.
  access_.write(g6::kRlcCntl, g6::kRlcCntl_RlcEnable.mask());
  set_context_interrupts(true);
  access_.time().delay_us(kSettleUs);
  result.status = RlcStartStatus::Started;
  return result;
}

}  // namespace hardware::amd_si
