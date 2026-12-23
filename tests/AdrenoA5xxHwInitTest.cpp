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

// Host test of the A5xx register sequences (docs/Hardware/Qualcomm/AdrenoA5xx.md 5, 7, 15) against a register model: the clock-gating table in
// its three variants on and off, hardware-init steps 1 to 25 in order with every chip condition, the CP_PROTECT values of section 5, the hbb
// range check, resume with the GPMU domain polls (and their timeouts), and suspend with the VBIF halt (and its timeout and a dead GPU).
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

W at(uint32_t dword, uint64_t value) { return W{reg::byte(dword), value}; }

uint64_t last(const RegisterModel& model, uint32_t dword) {
  const auto values = model.writes_to(reg::byte(dword));
  return values.empty() ? ~uint64_t{0} : values.back();
}

void test_protect_table() {
  // The values of section 5, in slot order.
  constexpr uint32_t kExpected[kProtectEntries] = {0x62000010, 0x63000020, 0x64000040, 0x65000080, 0x66000100, 0x66000200,
                                                   0x6403e000, 0x6103d000, 0x66002000, 0x63002100, 0x65002200, 0x60002a80,
                                                   0x60003300, 0x610033c0, 0x630039a0, 0x640039c0, 0x64003a00, 0x6f040000};
  uint32_t table[kProtectEntries] = {};
  CHECK(protect_table(table));
  for (uint32_t i = 0; i < kProtectEntries; ++i) CHECK_EQ(table[i], kExpected[i]);
}

void test_clock_gating() {
  {
    RegisterModel gpu("gpu", kSpace);
    write_clock_gating(gpu, chip(ChipKind::A530), true);
    CHECK_EQ(last(gpu, reg::kRbbmClockCntlSp3), 0x02222222);
    CHECK_EQ(last(gpu, reg::kRbbmClockDelayRbCcuL13), 0x00000002);
    CHECK_EQ(last(gpu, reg::kRbbmClockHystUche), 0x00444444);
    CHECK(gpu.writes_to(reg::byte(reg::kRbbmClockDelayGpmu)).empty());   // A540 only
    CHECK_EQ(gpu.write_count(), 18 * 4 + 6 + 4 + 10 + 2);   // 18 per-instance rows, 6 UCHE, 4 RAC, 10 others, then CNTL and ISDB
    CHECK(gpu.wrote_in_order({at(reg::kRbbmClockCntlSp0, 0x02222222), at(reg::kRbbmClockCntlUche, 0x22222222),
                              at(reg::kRbbmClockDelayVfd, 0x2222), at(reg::kRbbmClockCntl, kClockCntlOn), at(reg::kRbbmIsdbCnt, kIsdbCntOn)}));
    const auto all = gpu.writes();
    CHECK(all.size() >= 2 && all[all.size() - 2].offset == reg::byte(reg::kRbbmClockCntl) && all.back().offset == reg::byte(reg::kRbbmIsdbCnt));
  }
  {
    RegisterModel gpu("gpu", kSpace);
    write_clock_gating(gpu, chip(ChipKind::A540), true);
    CHECK(gpu.wrote_in_order({at(reg::kRbbmClockDelayVfd, 0x2222), at(reg::kRbbmClockDelayGpmu, kA540GpmuDelayOn), at(reg::kRbbmClockHystGpmu, kA540GpmuHystOn),
                              at(reg::kRbbmClockCntl, kClockCntlOn)}));
    gpu.clear_log();
    write_clock_gating(gpu, chip(ChipKind::A540), false);
    for (const W& w : gpu.writes()) {
      if (w.offset == reg::byte(reg::kRbbmIsdbCnt)) CHECK_EQ(w.value, kIsdbCntOff);
      else CHECK_EQ(w.value, 0);
    }
  }
  {
    // Small chips: instance 0 only, the UCHE order CNTL2, CNTL3, CNTL4, CNTL, HYST_UCHE 0x00FFFFF4.
    RegisterModel gpu("gpu", kSpace);
    write_clock_gating(gpu, chip(ChipKind::A505), true);
    CHECK(gpu.writes_to(reg::byte(reg::kRbbmClockCntlSp1)).empty());
    CHECK_EQ(last(gpu, reg::kRbbmClockCntlSp0), 0x02222222);
    CHECK_EQ(last(gpu, reg::kRbbmClockHystUche), 0x00FFFFF4);
    CHECK(gpu.wrote_in_order({at(reg::kRbbmClockDelay3Tp0, 0x1111), at(reg::kRbbmClockCntl2Uche, 0x22222222), at(reg::kRbbmClockCntl3Uche, 0x22222222),
                              at(reg::kRbbmClockCntl4Uche, 0x00222222), at(reg::kRbbmClockCntlUche, 0x22222222), at(reg::kRbbmClockHystUche, 0x00FFFFF4)}));
    CHECK_EQ(gpu.write_count(), 18 + 6 + 4 + 10 + 2);
  }
  {
    // Medium chips: instances 0 and 1.
    RegisterModel gpu("gpu", kSpace);
    write_clock_gating(gpu, chip(ChipKind::A512), true);
    CHECK_EQ(last(gpu, reg::kRbbmClockCntlTp1), 0x22222222);
    CHECK(gpu.writes_to(reg::byte(reg::kRbbmClockCntlTp2)).empty());
    CHECK_EQ(last(gpu, reg::kRbbmClockHystUche), 0x00444444);
  }
}

void test_static_init_a530() {
  RegisterModel gpu("gpu", kSpace);
  gpu.define(reg::byte(reg::kRbDbgEcoCntl)).reset_value(0x00000800);
  CHECK(static_init(gpu, chip(ChipKind::A530), 15) == InitStatus::Ok);
  CHECK(gpu.violations().empty());
  CHECK(gpu.wrote_in_order({
      at(reg::kVbifRoundRobinQosArb, 3), at(reg::kRbbmPerfctrGpuBusyMasked, 0xFFFFFFFF), at(reg::kRbbmAhbCntl0, 1),
      at(reg::kRbbmInterfaceHangMaskCntl11, 0xF0000000), at(reg::kRbbmInterfaceHangMaskCntl18, 0xFFFFFFFF),
      at(reg::kRbbmInterfaceHangIntCntl, (1u << 30) | 0xFFFF), at(reg::kRbbmPerfctrCntl, 1), at(reg::kCpPerfctrCpSel0, 0),
      at(reg::kRbbmPerfctrRbbmSel0, 6), at(reg::kSpPerfctrSpSel0, 1), at(reg::kUcheCacheWays, 2), at(reg::kUcheTrapBase, 0xffff0000),
      at(reg::kUcheTrapBase + 1, 0x0001ffff), at(reg::kUcheWriteThruBase, 0xffff0000), at(reg::kUcheGmemRangeMin, 0x00100000),
      at(reg::kUcheGmemRangeMax, 0x00100000 + 1024 * 1024 - 1), at(reg::kCpMeqThresholds, 0x40), at(reg::kCpMerciuSize, 0x40),
      at(reg::kCpRoqThresholds2, 0x80000060), at(reg::kCpRoqThresholds1, 0x40201B16),
      at(reg::kPcDbgEcoCntl, (0x400u << 11) | (0x300u << 22) | (1u << 8)), at(reg::kUcheModeCntl, 1u << 29),
      at(reg::kCpChickenDbg, 0x02000000), at(reg::kRbbmAhbCntl1, 0xA6FFFFFF), at(reg::kRbbmClockCntlSp0, 0x02222222),
      at(reg::kRbbmClockCntl, kClockCntlOn), at(reg::kRbbmIsdbCnt, kIsdbCntOn), at(reg::kRbbmAhbCntl2, 0x3F),
      at(reg::kTpl1ModeCntl, 2u << 7), at(reg::kRbModeCntl, 2u << 1), at(reg::kCpProtectCntl, 7), at(reg::kCpProtectReg, 0x62000010),
      at(reg::kCpProtectReg + 17, 0x6f040000), at(reg::kRbbmSecvidTsbCntl, 0), at(reg::kRbbmSecvidTsbTrustedBaseLo, 0),
      at(reg::kRbbmSecvidTsbTrustedSize, 0), at(reg::kCpAddrModeCntl, 1), at(reg::kRbbmSecvidTsbAddrModeCntl, 1)}));
  // Not on A530: VBIF_GATE_OFF_WRREQ_EN, UCHE_DBG_ECO_CNTL_2, the RB sampler and CCU bits, LMLOADKILL.
  CHECK(gpu.writes_to(reg::byte(reg::kVbifGateOffWrreqEn)).empty());
  CHECK(gpu.writes_to(reg::byte(reg::kUcheDbgEcoCntl2)).empty());
  CHECK(gpu.writes_to(reg::byte(reg::kRbDbgEcoCntl)).empty());
  CHECK(gpu.writes_to(reg::byte(reg::kHlsqDbgEcoCntl)).empty());
  CHECK_EQ(last(gpu, reg::kVpcDbgEcoCntl), 1u << 10);
  for (uint32_t r : kAddrModeRegisters) CHECK_EQ(last(gpu, r), 1);
  CHECK(gpu.writes_to(reg::byte(reg::kCpProtectReg + 18)).empty());
}

void test_static_init_conditions() {
  {
    // A540: gate-off, UCHE hbb, LMLOADKILL (VPC bit 23 set, HLSQ bit 18 cleared, other bits kept).
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kHlsqDbgEcoCntl)).reset_value(0x00040001);
    CHECK(static_init(gpu, chip(ChipKind::A540), 14) == InitStatus::Ok);
    CHECK_EQ(last(gpu, reg::kVbifGateOffWrreqEn), 9);
    CHECK_EQ(last(gpu, reg::kUcheDbgEcoCntl2), 1);
    CHECK_EQ(last(gpu, reg::kTpl1ModeCntl), 1u << 7);
    CHECK_EQ(last(gpu, reg::kRbModeCntl), 1u << 1);
    CHECK_EQ(gpu.peek(reg::byte(reg::kVpcDbgEcoCntl)), (1u << 10) | (1u << 23));
    CHECK_EQ(gpu.peek(reg::byte(reg::kHlsqDbgEcoCntl)), 0x00000001);
    CHECK_EQ(last(gpu, reg::kPcDbgEcoCntl), (0x400u << 11) | (0x300u << 22));   // no TWO_PASS_USE_WFI
    CHECK(gpu.writes_to(reg::byte(reg::kRbbmInterfaceHangMaskCntl11)).empty());
  }
  {
    // A510: CCU context-done fix clears RB_DBG_ECO_CNTL bit 11 and keeps the rest.
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kRbDbgEcoCntl)).reset_value(0x00000801);
    CHECK(static_init(gpu, chip(ChipKind::A510), 14) == InitStatus::Ok);
    CHECK_EQ(gpu.peek(reg::byte(reg::kRbDbgEcoCntl)), 0x00000001);
    CHECK_EQ(last(gpu, reg::kCpMerciuSize), 0x20);
    CHECK_EQ(last(gpu, reg::kPcDbgEcoCntl), (0x200u << 11) | (0x200u << 22));
  }
  {
    // A505: RB sampler DP2 (bit 9 set), TWO_PASS_USE_WFI.
    RegisterModel gpu("gpu", kSpace);
    CHECK(static_init(gpu, chip(ChipKind::A505), 16) == InitStatus::Ok);
    CHECK_EQ(gpu.peek(reg::byte(reg::kRbDbgEcoCntl)), 1u << 9);
    CHECK_EQ(last(gpu, reg::kPcDbgEcoCntl), (0x100u << 11) | (0x100u << 22) | (1u << 8));
    CHECK_EQ(last(gpu, reg::kUcheGmemRangeMax), 0x00100000 + 136 * 1024 - 1);
    CHECK_EQ(last(gpu, reg::kRbModeCntl), 3u << 1);
  }
  {
    // hbb out of range: nothing is written.
    RegisterModel gpu("gpu", kSpace);
    CHECK(static_init(gpu, chip(ChipKind::A510), 0) == InitStatus::BadHighestBankBit);
    CHECK(static_init(gpu, chip(ChipKind::A510), 12) == InitStatus::BadHighestBankBit);
    CHECK(static_init(gpu, chip(ChipKind::A510), 17) == InitStatus::BadHighestBankBit);
    CHECK_EQ(gpu.write_count(), 0);
    CHECK(StringView(init_status_name(InitStatus::BadHighestBankBit)).size() > 0);
  }
}

void test_resume() {
  {
    // No GPMU: halt the SP clock, gating on, then restart it with a read-modify-write that clears [7:0].
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    CHECK(resume_gpu(gpu, chip(ChipKind::A512), time) == PowerStatus::Ok);
    const auto cntl = gpu.writes_to(reg::byte(reg::kRbbmClockCntl));
    CHECK(cntl.size() == 3 && cntl[0] == kClockCntlSpHalt && cntl[1] == kClockCntlOn && cntl[2] == (kClockCntlOn & ~0xFFu));
    CHECK(gpu.writes().front().offset == reg::byte(reg::kRbbmClockCntl));
  }
  {
    // A530: RB/CCU then SP, 3 us settle, polls of bit 20.
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kGpmuRbccuPwrClkStatus)).reset_value(kGpmuPowerStatusOn);
    gpu.define(reg::byte(reg::kGpmuSpPwrClkStatus)).script({0, 0, kGpmuPowerStatusOn}).reset_value(kGpmuPowerStatusOn);
    FakeDriverTime time;
    CHECK(resume_gpu(gpu, chip(ChipKind::A530), time) == PowerStatus::Ok);
    CHECK(gpu.wrote_exactly({at(reg::kGpmuRbccuPowerCntl, kGpmuPowerOn), at(reg::kGpmuSpPowerCntl, kGpmuPowerOn)}));
    CHECK(time.total_delay_us() >= kGpmuPowerSettleUs);
    CHECK(gpu.read_count(reg::byte(reg::kGpmuSpPwrClkStatus)) >= 3);
  }
  {
    // The RB/CCU domain never comes: resume fails within the 20 us, the SP domain is not touched.
    RegisterModel gpu("gpu", kSpace);
    FakeDriverTime time;
    CHECK(resume_gpu(gpu, chip(ChipKind::A540), time) == PowerStatus::RbccuTimeout);
    CHECK(gpu.writes_to(reg::byte(reg::kGpmuSpPowerCntl)).empty());
    CHECK(time.total_delay_us() <= kGpmuPowerSettleUs + kGpmuPowerTimeoutUs + 2 * kGpmuPowerPollUs);
  }
  {
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kGpmuRbccuPwrClkStatus)).reset_value(kGpmuPowerStatusOn);
    FakeDriverTime time;
    CHECK(resume_gpu(gpu, chip(ChipKind::A540), time) == PowerStatus::SpTimeout);
    CHECK(StringView(power_status_name(PowerStatus::SpTimeout)).size() > 0);
  }
  {
    // A dead GPU (all ones) reads the status bit as set: the poll passes, as on hardware; nothing crashes.
    RegisterModel gpu("gpu", kSpace);
    gpu.set_dead(true);
    FakeDriverTime time;
    CHECK(resume_gpu(gpu, chip(ChipKind::A530), time) == PowerStatus::Ok);
  }
}

void test_suspend() {
  {
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kVbifXinHaltCtrl1)).script({0x3, 0x7});
    FakeDriverTime time;
    CHECK(suspend_gpu(gpu, chip(ChipKind::A510), time) == PowerStatus::Ok);
    CHECK(gpu.wrote_exactly({at(reg::kVbifXinHaltCtrl0, 0x7), at(reg::kVbifXinHaltCtrl0, 0), at(reg::kRbbmBlockSwResetCmd, kBlockResetVbifFifos),
                             at(reg::kRbbmBlockSwResetCmd, 0)}));
  }
  {
    // A540: mask 0xF, no FIFO reset.
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kVbifXinHaltCtrl1)).reset_value(0xF);
    FakeDriverTime time;
    CHECK(suspend_gpu(gpu, chip(ChipKind::A540), time) == PowerStatus::Ok);
    CHECK(gpu.wrote_exactly({at(reg::kVbifXinHaltCtrl0, 0xF), at(reg::kVbifXinHaltCtrl0, 0)}));
  }
  {
    // A timeout after 1 s: reported, the halt request is still taken back and the FIFO reset still done.
    RegisterModel gpu("gpu", kSpace);
    gpu.define(reg::byte(reg::kVbifXinHaltCtrl1)).reset_value(0x7);
    FakeDriverTime time;
    CHECK(suspend_gpu(gpu, chip(ChipKind::A530), time) == PowerStatus::VbifTimeout);
    CHECK(time.total_delay_us() >= kVbifHaltTimeoutUs && time.total_delay_us() <= kVbifHaltTimeoutUs + 2 * kVbifHaltPollUs);
    CHECK(gpu.wrote_exactly({at(reg::kVbifXinHaltCtrl0, 0xF), at(reg::kVbifXinHaltCtrl0, 0), at(reg::kRbbmBlockSwResetCmd, kBlockResetVbifFifos),
                             at(reg::kRbbmBlockSwResetCmd, 0)}));
  }
}

}  // namespace

int main() {
  test_protect_table();
  test_clock_gating();
  test_static_init_a530();
  test_static_init_conditions();
  test_resume();
  test_suspend();
  if (g_failed) {
    printf("AdrenoA5xxHwInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxHwInitTest: all passed\n");
  return 0;
}
