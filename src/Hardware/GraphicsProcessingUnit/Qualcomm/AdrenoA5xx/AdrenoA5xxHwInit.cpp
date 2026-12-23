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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"

namespace hardware::adreno_a5xx {

using driver::IRegisterSpace;

namespace {

void w(IRegisterSpace& gpu, uint32_t reg, uint32_t value) { gpu.write32(reg::byte(reg), value); }
void w64(IRegisterSpace& gpu, uint32_t reg, uint64_t value) { gpu.write64_split(reg::byte(reg), value); }
void set_bits(IRegisterSpace& gpu, uint32_t reg, uint32_t bits) { gpu.set_bits32(reg::byte(reg), bits); }
void clear_bits(IRegisterSpace& gpu, uint32_t reg, uint32_t bits) { gpu.clear_bits32(reg::byte(reg), bits); }

// One row of the clock-gating table of section 15: a register (instance 0 of a per-block register), how many instances it has (1 or 4, at
// consecutive offsets), the value with gating on, and the value the small chips (A505/A506/A508) use instead where it differs.
struct GatingRow {
  uint32_t reg;
  uint8_t instances;
  uint32_t on;
  uint32_t small_on;
};

constexpr GatingRow kGatingRows[] = {
    {reg::kRbbmClockCntlSp0, 4, 0x02222222, 0x02222222},          {reg::kRbbmClockCntl2Sp0, 4, 0x02222220, 0x02222220},
    {reg::kRbbmClockHystSp0, 4, 0x0000F3CF, 0x0000F3CF},          {reg::kRbbmClockDelaySp0, 4, 0x00000080, 0x00000080},
    {reg::kRbbmClockCntlTp0, 4, 0x22222222, 0x22222222},          {reg::kRbbmClockCntl2Tp0, 4, 0x22222222, 0x22222222},
    {reg::kRbbmClockCntl3Tp0, 4, 0x00002222, 0x00002222},         {reg::kRbbmClockHystTp0, 4, 0x77777777, 0x77777777},
    {reg::kRbbmClockHyst2Tp0, 4, 0x77777777, 0x77777777},         {reg::kRbbmClockHyst3Tp0, 4, 0x00007777, 0x00007777},
    {reg::kRbbmClockDelayTp0, 4, 0x11111111, 0x11111111},         {reg::kRbbmClockDelay2Tp0, 4, 0x11111111, 0x11111111},
    {reg::kRbbmClockDelay3Tp0, 4, 0x00001111, 0x00001111},        {reg::kRbbmClockCntlUche, 1, 0x22222222, 0x22222222},
    {reg::kRbbmClockCntl2Uche, 1, 0x22222222, 0x22222222},        {reg::kRbbmClockCntl3Uche, 1, 0x22222222, 0x22222222},
    {reg::kRbbmClockCntl4Uche, 1, 0x00222222, 0x00222222},        {reg::kRbbmClockHystUche, 1, 0x00444444, 0x00FFFFF4},
    {reg::kRbbmClockDelayUche, 1, 0x00000002, 0x00000002},        {reg::kRbbmClockCntlRb0, 4, 0x22222222, 0x22222222},
    {reg::kRbbmClockCntl2Rb0, 4, 0x00222222, 0x00222222},         {reg::kRbbmClockCntlCcu0, 4, 0x00022220, 0x00022220},
    {reg::kRbbmClockCntlRac, 1, 0x05522222, 0x05522222},          {reg::kRbbmClockCntl2Rac, 1, 0x00505555, 0x00505555},
    {reg::kRbbmClockHystRbCcu0, 4, 0x04040404, 0x04040404},       {reg::kRbbmClockHystRac, 1, 0x07444044, 0x07444044},
    {reg::kRbbmClockDelayRbCcuL10, 4, 0x00000002, 0x00000002},    {reg::kRbbmClockDelayRac, 1, 0x00010011, 0x00010011},
    {reg::kRbbmClockCntlTseRasRbbm, 1, 0x04222222, 0x04222222},   {reg::kRbbmClockModeGpc, 1, 0x02222222, 0x02222222},
    {reg::kRbbmClockModeVfd, 1, 0x00002222, 0x00002222},          {reg::kRbbmClockHystTseRasRbbm, 1, 0, 0},
    {reg::kRbbmClockHystGpc, 1, 0x04104004, 0x04104004},          {reg::kRbbmClockHystVfd, 1, 0, 0},
    {reg::kRbbmClockDelayHlsq, 1, 0, 0},                          {reg::kRbbmClockDelayTseRasRbbm, 1, 0x00004000, 0x00004000},
    {reg::kRbbmClockDelayGpc, 1, 0x00000200, 0x00000200},         {reg::kRbbmClockDelayVfd, 1, 0x00002222, 0x00002222},
};
// The rows of the UCHE CNTL registers (indices into kGatingRows) and the order the small chips write them in.
constexpr uint32_t kUcheCntlRow = 13;
static_assert(kGatingRows[kUcheCntlRow].reg == reg::kRbbmClockCntlUche && kGatingRows[kUcheCntlRow + 3].reg == reg::kRbbmClockCntl4Uche);
constexpr uint32_t kSmallUcheOrder[] = {kUcheCntlRow + 1, kUcheCntlRow + 2, kUcheCntlRow + 3, kUcheCntlRow};

void write_row(IRegisterSpace& gpu, const GatingRow& row, uint8_t instances, bool small, bool on) {
  const uint32_t value = on ? (small ? row.small_on : row.on) : 0;
  const uint8_t count = row.instances == 1 ? 1 : instances;
  for (uint8_t i = 0; i < count; ++i) w(gpu, row.reg + i, value);
}

}  // namespace

void write_clock_gating(IRegisterSpace& gpu, const ChipInfo& chip, bool on) {
  const bool small = chip.clock_gating == ClockGating::Small;
  const uint8_t instances = chip.gating_instances();
  constexpr uint32_t kRows = sizeof(kGatingRows) / sizeof(kGatingRows[0]);
  for (uint32_t i = 0; i < kRows; ++i) {
    if (small && i >= kUcheCntlRow && i < kUcheCntlRow + 4) {
      if (i == kUcheCntlRow) {
        for (uint32_t row : kSmallUcheOrder) write_row(gpu, kGatingRows[row], instances, small, on);
      }
      continue;
    }
    write_row(gpu, kGatingRows[i], instances, small, on);
  }
  if (chip.kind == ChipKind::A540) {
    w(gpu, reg::kRbbmClockDelayGpmu, on ? kA540GpmuDelayOn : 0);
    w(gpu, reg::kRbbmClockHystGpmu, on ? kA540GpmuHystOn : 0);
  }
  w(gpu, reg::kRbbmClockCntl, on ? kClockCntlOn : 0);
  w(gpu, reg::kRbbmIsdbCnt, on ? kIsdbCntOn : kIsdbCntOff);
}

bool protect_table(uint32_t (&out)[kProtectEntries]) {
  for (uint32_t i = 0; i < kProtectEntries; ++i) {
    const Optional<uint32_t> entry = adreno_cs::protect_entry_old(kProtectRanges[i].first_register, kProtectRanges[i].count);
    if (!entry.has_value()) [[unlikely]] return false;
    out[i] = entry.value();
  }
  return true;
}

const char* init_status_name(InitStatus status) {
  switch (status) {
    case InitStatus::Ok: return "ok";
    case InitStatus::BadHighestBankBit: return "highest bank bit out of range";
    case InitStatus::ProtectTable: return "protect table";
  }
  return "unknown";
}

static_assert(kAddrModeRegisters[0] == reg::kCpAddrModeCntl && kAddrModeRegisters[1] == reg::kVscAddrModeCntl &&
              kAddrModeRegisters[2] == reg::kGrasAddrModeCntl && kAddrModeRegisters[3] == reg::kRbAddrModeCntl &&
              kAddrModeRegisters[4] == reg::kPcAddrModeCntl && kAddrModeRegisters[5] == reg::kHlsqAddrModeCntl &&
              kAddrModeRegisters[6] == reg::kVfdAddrModeCntl && kAddrModeRegisters[7] == reg::kVpcAddrModeCntl &&
              kAddrModeRegisters[8] == reg::kUcheAddrModeCntl && kAddrModeRegisters[9] == reg::kSpAddrModeCntl &&
              kAddrModeRegisters[10] == reg::kTpl1AddrModeCntl && kAddrModeRegisters[11] == reg::kRbbmSecvidTsbAddrModeCntl);

InitStatus static_init(IRegisterSpace& gpu, const ChipInfo& chip, uint8_t hbb) {
  // Step 20 needs hbb - 13 in a 2-bit field.
  if (hbb < 13 || hbb > 16) [[unlikely]] return InitStatus::BadHighestBankBit;
  uint32_t protect[kProtectEntries];
  if (!protect_table(protect)) [[unlikely]] return InitStatus::ProtectTable;
  const uint32_t bank = hbb - 13u;

  w(gpu, reg::kVbifRoundRobinQosArb, 0x3);                                                    // 1
  if (chip.has(quirk::kGateOffWrreq)) w(gpu, reg::kVbifGateOffWrreqEn, 0x9);                 // 2
  w(gpu, reg::kRbbmPerfctrGpuBusyMasked, 0xFFFFFFFF);                                         // 3
  w(gpu, reg::kRbbmAhbCntl0, 0x1);                                                            // 4
  if (chip.has(quirk::kFaultDetectMask)) {                                                    // 5
    w(gpu, reg::kRbbmInterfaceHangMaskCntl11, 0xF0000000);
    for (uint32_t r = reg::kRbbmInterfaceHangMaskCntl12; r <= reg::kRbbmInterfaceHangMaskCntl18; ++r) w(gpu, r, 0xFFFFFFFF);
  }
  w(gpu, reg::kRbbmInterfaceHangIntCntl, kInterfaceHangCntl);                                 // 6
  w(gpu, reg::kRbbmPerfctrCntl, 1);                                                           // 7
  w(gpu, reg::kCpPerfctrCpSel0, enums::a5xx_cp_perfcounter_select::kPerfCpAlwaysCount);
  w(gpu, reg::kRbbmPerfctrRbbmSel0, 6);
  w(gpu, reg::kSpPerfctrSpSel0, enums::a5xx_sp_perfcounter_select::kPerfSpAluWorkingCycles);
  w(gpu, reg::kUcheCacheWays, 2);                                                             // 8
  w64(gpu, reg::kUcheTrapBase, kUcheTrapBase);                                                // 9
  w64(gpu, reg::kUcheWriteThruBase, kUcheTrapBase);
  w64(gpu, reg::kUcheGmemRangeMin, kGmemBase);                                                // 10
  w64(gpu, reg::kUcheGmemRangeMax, kGmemBase + chip.gmem_bytes - 1);
  w(gpu, reg::kCpMeqThresholds, chip.cp_queues.meq_thresholds);                               // 11
  w(gpu, reg::kCpMerciuSize, chip.cp_queues.merciu_size);
  w(gpu, reg::kCpRoqThresholds2, chip.cp_queues.roq_thresholds_2);
  w(gpu, reg::kCpRoqThresholds1, chip.cp_queues.roq_thresholds_1);
  uint32_t pc_eco = (uint32_t{chip.pc_primitive_a} << 11) | (uint32_t{chip.pc_primitive_b} << 22);   // 12
  if (chip.has(quirk::kTwoPassUseWfi)) pc_eco |= 1u << 8;
  w(gpu, reg::kPcDbgEcoCntl, pc_eco);
  if (chip.has(quirk::kRbSamplerDp2)) set_bits(gpu, reg::kRbDbgEcoCntl, 1u << 9);             // 13
  w(gpu, reg::kUcheModeCntl, kUcheModeGlobalFilterOff);                                       // 14
  w(gpu, reg::kCpChickenDbg, kCpChickenRetentionFlops);                                       // 15
  w(gpu, reg::kRbbmAhbCntl1, kAhbCntl1);                                                      // 16
  if (chip.has(quirk::kCcuContextDoneFix)) clear_bits(gpu, reg::kRbDbgEcoCntl, 1u << 11);     // 17
  write_clock_gating(gpu, chip, true);                                                        // 18
  w(gpu, reg::kRbbmAhbCntl2, kAhbCntl2);                                                      // 19
  w(gpu, reg::kTpl1ModeCntl, bank << 7);                                                      // 20
  w(gpu, reg::kRbModeCntl, bank << 1);
  if (chip.has(quirk::kGateOffWrreq)) w(gpu, reg::kUcheDbgEcoCntl2, bank);
  set_bits(gpu, reg::kVpcDbgEcoCntl, 1u << 10);                                               // 21
  if (adreno_cs::program_protect(gpu, adreno_cs::Generation::A5xx, ArrayView<const uint32_t>(protect, kProtectEntries)) !=   // 22
      adreno_cs::InitError::None) [[unlikely]]
    return InitStatus::ProtectTable;
  w(gpu, reg::kRbbmSecvidTsbCntl, 0);                                                         // 23
  w64(gpu, reg::kRbbmSecvidTsbTrustedBaseLo, 0);
  w(gpu, reg::kRbbmSecvidTsbTrustedSize, 0);
  for (uint32_t r : kAddrModeRegisters) w(gpu, r, 1);                                         // 24
  if (chip.has(quirk::kLmLoadKillDisable)) {                                                  // 25
    set_bits(gpu, reg::kVpcDbgEcoCntl, 1u << 23);
    clear_bits(gpu, reg::kHlsqDbgEcoCntl, 1u << 18);
  }
  return InitStatus::Ok;
}

const char* power_status_name(PowerStatus status) {
  switch (status) {
    case PowerStatus::Ok: return "ok";
    case PowerStatus::RbccuTimeout: return "RB/CCU power domain did not come on";
    case PowerStatus::SpTimeout: return "SP power domain did not come on";
    case PowerStatus::VbifTimeout: return "VBIF halt not acknowledged";
  }
  return "unknown";
}

PowerStatus resume_gpu(IRegisterSpace& gpu, const ChipInfo& chip, driver::ITimeSource& time) {
  if (!chip.has_gpmu()) {
    w(gpu, reg::kRbbmClockCntl, kClockCntlSpHalt);
    write_clock_gating(gpu, chip, true);
    clear_bits(gpu, reg::kRbbmClockCntl, 0xFF);
    return PowerStatus::Ok;
  }
  // RB/CCU first, to limit the voltage droop.
  w(gpu, reg::kGpmuRbccuPowerCntl, kGpmuPowerOn);
  time.delay_us(kGpmuPowerSettleUs);
  if (!gpu.poll32(reg::byte(reg::kGpmuRbccuPwrClkStatus), kGpmuPowerStatusOn, kGpmuPowerStatusOn, time, kGpmuPowerTimeoutUs, kGpmuPowerPollUs))
      [[unlikely]]
    return PowerStatus::RbccuTimeout;
  w(gpu, reg::kGpmuSpPowerCntl, kGpmuPowerOn);
  if (!gpu.poll32(reg::byte(reg::kGpmuSpPwrClkStatus), kGpmuPowerStatusOn, kGpmuPowerStatusOn, time, kGpmuPowerTimeoutUs, kGpmuPowerPollUs)) [[unlikely]]
    return PowerStatus::SpTimeout;
  return PowerStatus::Ok;
}

PowerStatus suspend_gpu(IRegisterSpace& gpu, const ChipInfo& chip, driver::ITimeSource& time) {
  const uint32_t mask = chip.vbif_xin_mask;
  w(gpu, reg::kVbifXinHaltCtrl0, mask);
  const bool halted = gpu.poll32(reg::byte(reg::kVbifXinHaltCtrl1), mask, mask, time, kVbifHaltTimeoutUs, kVbifHaltPollUs);
  w(gpu, reg::kVbifXinHaltCtrl0, 0);
  if (chip.has(quirk::kVbifFifoReset)) {
    w(gpu, reg::kRbbmBlockSwResetCmd, kBlockResetVbifFifos);
    w(gpu, reg::kRbbmBlockSwResetCmd, 0);
  }
  if (!halted) [[unlikely]] return PowerStatus::VbifTimeout;
  return PowerStatus::Ok;
}

}  // namespace hardware::adreno_a5xx
