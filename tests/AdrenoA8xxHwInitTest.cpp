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

// hw_init steps 2 to 21, the UBWC values and the CP protection sequence (AdrenoA8xx.md section 7) against the banked register model: which
// copy (pipe) every value lands in, the order of the steps, the GMU registers, the values kept for later steps, and the refusals.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <utility>
#include <vector>
#include "FakeAdrenoA8xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "RegisterModel.hpp"

using namespace hardware::adreno_a8xx;
using drivertest::FakeAdrenoA8xxGpu;
using drivertest::RegisterModel;
using hardware::adreno_gmu::AdrenoGmuRegisterMap;
namespace g = reg::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint64_t kGmuLength = 0x30000;

struct Rig {
  FakeAdrenoA8xxGpu gpu;
  RegisterModel gmu{"gmu", kGmuLength};
  AdrenoA8xxAperture aperture{gpu};
  AdrenoGmuRegisterMap map;
  explicit Rig(const ChipInfo& chip) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset};
    const bool bound = map.bind(*gmu_chip(chip), hardware::adreno_gmu::PowerControl::Gmu, spaces) == AdrenoGmuRegisterMap::Status::Ok;
    CHECK(bound);
  }
  uint64_t gmu_byte(uint32_t reg) const { return uint64_t{reg} * 4 - kGmuOffset; }
};

// Index of the first write of `reg` (in `pipe`, or any pipe for -1) in the log; -1 when none.
int first_write(const std::vector<FakeAdrenoA8xxGpu::Access>& log, uint32_t reg, int pipe = -1) {
  for (size_t i = 0; i < log.size(); ++i) {
    const FakeAdrenoA8xxGpu::Access& a = log[i];
    if (a.write && a.reg == reg && (pipe < 0 || static_cast<int>((a.aperture >> 12) & 0xf) == pipe)) return static_cast<int>(i);
  }
  return -1;
}

void test_ubwc_values() {
  UbwcRegisters r;
  // SM8750: UBWC 5.0, highest bank bit 16, swizzling on.
  CHECK(ubwc_registers({5, 0, 16, true, true, false}, &r) == UbwcStatus::Ok);
  CHECK(r.gras_nc_mode_cntl == 0x60 && r.rb_ccu_nc_mode_cntl == 0x6 && r.rb_cmp_nc_mode_cntl == 0x20006);
  CHECK(r.sp_nc_mode_cntl == 0x26 && r.tpl1_nc_mode_cntl == 0x6 && !r.version_out_of_range);
  // Glymur: UBWC 5.0, level 2/3 swizzling off.
  CHECK(ubwc_registers({5, 0, 16, false, false, false}, &r) == UbwcStatus::Ok);
  CHECK(r.gras_nc_mode_cntl == 0x78 && r.rb_ccu_nc_mode_cntl == 0x36 && r.sp_nc_mode_cntl == 0x3026 && r.tpl1_nc_mode_cntl == 0xc6);
  // Kaanapali: UBWC 6.0 with 16.
  CHECK(ubwc_registers({6, 0, 16, true, true, false}, &r) == UbwcStatus::Ok);
  CHECK(r.rb_cmp_nc_mode_cntl == (5u << 15 | 1u << 6 | 1u << 2 | 1u << 1) && r.rb_ccu_nc_mode_cntl == (1u << 6 | 3u << 1));
  // UBWC 4.0 with bank bit 17 (hbb 4: hbb_hi 1, hbb_lo 0).
  CHECK(ubwc_registers({4, 0, 17, true, true, false}, &r) == UbwcStatus::Ok);
  CHECK(r.rb_cmp_nc_mode_cntl == (2u << 15 | 1u << 4 | 1u << 3 | 1u << 2 | 1u << 1));
  CHECK(r.rb_ccu_nc_mode_cntl == 0x8 && r.sp_nc_mode_cntl == (1u << 10 | 0x20) && r.tpl1_nc_mode_cntl == 0x10 && r.gras_nc_mode_cntl == 0x80);
  // UBWC 1.0 and the 64-byte access: logged as out of range, programmed anyway.
  CHECK(ubwc_registers({1, 0, 13, true, true, true}, &r) == UbwcStatus::Ok);
  CHECK(r.version_out_of_range && r.sp_nc_mode_cntl == (0x20u | 1u << 3 | 1u) && r.tpl1_nc_mode_cntl == (1u << 3 | 1u));
  CHECK(r.rb_cmp_nc_mode_cntl == (1u << 3 | 1u));
  CHECK(ubwc_registers({7, 1, 16, true, true, false}, &r) == UbwcStatus::Ok && r.version_out_of_range);
  // The version tags.
  CHECK(ubwc_version_tag(2, 9) == 0 && ubwc_version_tag(3, 0) == 1 && ubwc_version_tag(4, 2) == 2 && ubwc_version_tag(4, 3) == 3);
  CHECK(ubwc_version_tag(5, 0) == 4 && ubwc_version_tag(6, 0) == 5 && ubwc_version_tag(7, 0) == 6);
  // A bank bit the fields cannot hold.
  CHECK(ubwc_registers({5, 0, 12, true, true, false}, &r) == UbwcStatus::BadBankBit && r.gras_nc_mode_cntl == 0);
  // hbb_hi is one bit: bank bit 21 (hbb 8, hbb_hi 2) would set l2dis in RB_CCU_NC_MODE_CNTL and bit 5 of TPL1_NC_MODE_CNTL.
  CHECK(ubwc_registers({5, 0, 21, true, true, false}, &r) == UbwcStatus::BadBankBit && r.rb_ccu_nc_mode_cntl == 0);
  CHECK(ubwc_registers({5, 0, 28, true, true, false}, &r) == UbwcStatus::BadBankBit);
  // The largest bank bit: hbb 7 (hbb_hi 1, hbb_lo 3), swizzling on, so nothing else is set in the fields hbb shares a register with.
  CHECK(ubwc_registers({5, 0, 20, true, true, false}, &r) == UbwcStatus::Ok && r.gras_nc_mode_cntl == (7u << 5));
  CHECK(r.rb_ccu_nc_mode_cntl == (1u << 3 | 3u << 1) && r.tpl1_nc_mode_cntl == (1u << 4 | 3u << 1));
  CHECK(r.sp_nc_mode_cntl == (1u << 10 | 2u << 4 | 3u << 1));
}

void test_ubwc_pipes() {
  const ChipInfo& chip = *find_chip(0x44050001);
  Rig rig(chip);
  UbwcRegisters r;
  CHECK(ubwc_registers({5, 0, 16, true, true, false}, &r) == UbwcStatus::Ok);
  {
    AdrenoA8xxAperture::Scope scope(rig.aperture);
    program_ubwc(scope, r);
  }
  FakeAdrenoA8xxGpu& gpu = rig.gpu;
  CHECK(gpu.peek(g::kGrasNcModeCntl, 2) == 0x60 && gpu.peek(g::kGrasNcModeCntl, 1) == 0x60 && !gpu.written(g::kGrasNcModeCntl, 0));
  CHECK(gpu.peek(g::kRbCcuNcModeCntl, 1) == 0x6 && gpu.peek(g::kRbCmpNcModeCntl, 1) == 0x20006 && !gpu.written(g::kRbCcuNcModeCntl, 0));
  CHECK(gpu.peek(g::kSpNcModeCntl, 0) == 0x26 && gpu.peek(g::kTpl1NcModeCntl, 0) == 0x6 && !gpu.written(g::kSpNcModeCntl, 1));
  const auto log = gpu.accesses();
  CHECK(first_write(log, g::kGrasNcModeCntl, 2) < first_write(log, g::kGrasNcModeCntl, 1));
  CHECK(gpu.aperture() == 0);
}

void test_protect(const ChipInfo& chip) {
  Rig rig(chip);
  uint32_t written = 0;
  {
    AdrenoA8xxAperture::Scope scope(rig.aperture);
    CHECK(program_protect(scope, *chip.protect, &written) == HwInitError::None);
  }
  FakeAdrenoA8xxGpu& gpu = rig.gpu;
  uint32_t nonzero = 0, last = 0;
  for (uint32_t i = 0; i < chip.protect->entries.size(); ++i) {
    const uint32_t e = chip.protect->entries[i];
    if (e) {
      ++nonzero;
      last = e;
      CHECK(gpu.peek(g::kCpProtectGlobal.at(i), 0) == e);
    } else {
      CHECK(!gpu.written(g::kCpProtectGlobal.at(i), 0));
    }
  }
  CHECK(written == nonzero);
  for (uint32_t pipe : {1u, 2u}) {
    CHECK(gpu.peek(g::kCpProtectCntlPipe, pipe) == kProtectCntlPipe);
    CHECK(gpu.peek(g::kCpProtectPipe.at(15), pipe) == last);
  }
  // Not in any other copy.
  for (uint32_t pipe : {0u, 3u, 4u, 5u, 6u, 7u}) CHECK(!gpu.written(g::kCpProtectCntlPipe, pipe) && !gpu.written(g::kCpProtectPipe.at(15), pipe));
  // The protect entries are global: none landed in a pipe's copy.
  for (const FakeAdrenoA8xxGpu::Access& a : gpu.accesses())
    if (a.write && a.reg >= g::kCpProtectGlobal.first && a.reg < g::kCpProtectGlobal.first + 64) CHECK(a.aperture == 0);
  // Control first, then the table, then slot 15.
  const auto log = gpu.accesses();
  CHECK(first_write(log, g::kCpProtectCntlPipe, 2) < first_write(log, g::kCpProtectGlobal.at(0), 0));
  CHECK(first_write(log, g::kCpProtectGlobal.at(0), 0) < first_write(log, g::kCpProtectPipe.at(15), 1));
  CHECK(kProtectCntlPipe == (g::kCpProtectCntlPipe_AccessProtEn.place(1) | g::kCpProtectCntlPipe_AccessFaultOnViolEn.place(1) |
                             g::kCpProtectCntlPipe_LastSpanInfRange.place(1) | g::kCpProtectCntlPipe_HaltSqeRange.place(0xffff)));
}

void test_protect_refusals() {
  const ChipInfo& chip = *find_chip(0x44050001);
  Rig rig(chip);
  uint32_t big[65];
  for (uint32_t& e : big) e = 0x1000;
  const tables::ProtectTable too_large{"too_large", big};
  const uint32_t zeros[3] = {0, 0, 0};
  const tables::ProtectTable empty{"empty", zeros};
  {
    AdrenoA8xxAperture::Scope scope(rig.aperture);
    CHECK(program_protect(scope, too_large) == HwInitError::ProtectTooLarge);
    CHECK(program_protect(scope, empty) == HwInitError::ProtectEmpty);
    CHECK(program_protect(scope, tables::ProtectTable{"none", {}}) == HwInitError::ProtectEmpty);
    // Exactly 64 is accepted.
    CHECK(program_protect(scope, tables::ProtectTable{"full", ArrayView<const uint32_t>(big, 64)}) == HwInitError::None);
  }
  CHECK(rig.gpu.peek(g::kCpProtectGlobal.at(63)) == 0x1000);
  // A whole hw_init with a refused table writes nothing at all.
  ChipInfo bad = chip;
  bad.protect = &too_large;
  Rig other(chip);
  HwInitReport report;
  CHECK(program_hw_registers(other.aperture, other.map, bad, HwInitRegisters{}, &report) == HwInitError::ProtectTooLarge);
  CHECK(other.gpu.accesses().empty() && other.gmu.writes().empty());
  for (HwInitError e : {HwInitError::None, HwInitError::ProtectTooLarge, HwInitError::ProtectEmpty}) CHECK(hw_init_error_name(e)[0] != '?');
}

void test_hw_init(const ChipInfo& chip) {
  Rig rig(chip);
  // Bits 31:8 of the XOCLK_0 select are kept (step 17).
  rig.gmu.poke(rig.gmu_byte(g::kGmuCxGmuPowerCounterSelectXoclk0), 0xabcd1201);
  HwInitRegisters values;
  CHECK(ubwc_registers({5, 0, 16, true, true, false}, &values.ubwc) == UbwcStatus::Ok);
  HwInitReport report;
  CHECK(program_hw_registers(rig.aperture, rig.map, chip, values, &report) == HwInitError::None);
  FakeAdrenoA8xxGpu& gpu = rig.gpu;
  const auto log = gpu.accesses();
  CHECK(gpu.violations().empty() && rig.gmu.violations().empty());

  // Step 2 comes first: the aperture is cleared before anything else.
  CHECK(!log.empty() && log[0].write && log[0].reg == FakeAdrenoA8xxGpu::kApertureHost && log[0].value == 0);
  // Step 3: each halt release is read back at once.
  CHECK(log.size() > 4 && log[1].write && log[1].reg == g::kGbifHalt && log[1].value == 0 && !log[2].write && log[2].reg == g::kGbifHalt);
  CHECK(log[3].write && log[3].reg == g::kRbbmGbifHalt && !log[4].write && log[4].reg == g::kRbbmGbifHalt);
  // Steps 4 to 10, in order, all global.
  const std::vector<std::pair<uint32_t, uint32_t>> globals = {
      {g::kRbbmSecvidTsbCntl, 0},
      {g::kRbbmSecvidTsbTrustedBase, 0},
      {g::kRbbmSecvidTsbTrustedBase + 1, 0},
      {g::kRbbmSecvidTsbTrustedSize, 0},
      {g::kRbbmPerfctrGpuBusyMasked, 0xffffffff},
      {g::kUcheCcheGcGmemRangeMin, 0x4000000},
      {g::kUcheCcheGcGmemRangeMin + 1, 0},
      {g::kSpHlsqGcGmemRangeMin, 0x4000000},
      {g::kSpHlsqGcGmemRangeMin + 1, 0},
      {g::kUcheTrapBase, 0xfffff000},
      {g::kUcheTrapBase + 1, 0x0001ffff},
      {g::kUcheWriteThruBase, 0xfffff000},
      {g::kUcheWriteThruBase + 1, 0x0001ffff},
      {g::kUcheCcheTrapBase, 0xfffff000},
      {g::kUcheCcheTrapBase + 1, 0x0001ffff},
      {g::kUcheCcheWriteThruBase, 0xfffff000},
      {g::kUcheCcheWriteThruBase + 1, 0x0001ffff},
      {g::kRbbmPerfctrCntl, 1},
      {g::kRbbmSlicePerfctrCntl, 1},
      {g::kCpPerfctrCpSel.at(0), 1},
  };
  size_t at = 5;
  bool order_ok = true;
  for (const auto& [reg, value] : globals) {
    order_ok = order_ok && at < log.size() && log[at].write && log[at].reg == reg && log[at].value == value && log[at].aperture == 0;
    ++at;
  }
  CHECK(order_ok);
  // Step 12, global.
  for (uint32_t i = 0; i < 20; ++i) CHECK(gpu.peek(g::kTpl1BicubicWeightsTable.at(i)) == kBicubicWeights[i]);
  CHECK(!gpu.written(g::kTpl1BicubicWeightsTable.at(20)));
  CHECK(gpu.peek(g::kUcheClientPf) == 0x81);
  // Step 11 sits between 10 and 12.
  CHECK(first_write(log, g::kCpPerfctrCpSel.at(0)) < first_write(log, g::kGrasNcModeCntl));
  CHECK(first_write(log, g::kTpl1NcModeCntl) < first_write(log, g::kTpl1BicubicWeightsTable.at(0)));

  // Step 14: every entry in the copies of its pipe set (LPAC skipped), RB_GC_GMEM_PROTECT kept back.
  const int protect_at = first_write(log, g::kCpProtectCntlPipe);
  // Step 14 ends where step 15 starts (step 15 overrides the GEN2 lists' RBBM_INTERFACE_HANG_INT_CNTL = 0x0fffffff, as the order says).
  const int step15_at = first_write(log, g::kRbbmSliceInterfaceHangIntCntl) - 1;
  CHECK(step15_at > 0 && log[static_cast<size_t>(step15_at)].reg == g::kRbbmInterfaceHangIntCntl);
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> expected;
  uint32_t expected_writes = 0;
  bool saw_gmem_protect = false;
  for (const Pipe pipe : kNonContextPipes) {
    for (const tables::NonContextEntry& e : chip.non_context->entries) {
      if (!(e.pipes & pipe_bit(pipe))) continue;
      if (e.offset == g::kRbGcGmemProtect) {
        saw_gmem_protect = true;
        CHECK(report.gmem_protect == e.value);
        continue;
      }
      expected[{e.offset, static_cast<uint32_t>(pipe)}] = e.value;
      ++expected_writes;
    }
  }
  CHECK(report.non_context_writes == expected_writes);
  CHECK(report.has_gmem_protect == saw_gmem_protect);
  CHECK(first_write(log, g::kRbGcGmemProtect) == -1);
  for (const auto& [key, value] : expected) {
    // The last write of that copy before step 15.
    uint32_t seen = 0;
    bool found = false;
    for (int i = 0; i < step15_at; ++i) {
      const auto& a = log[static_cast<size_t>(i)];
      if (a.write && a.reg == key.first && ((a.aperture >> 12) & 0xf) == key.second) {
        seen = a.value;
        found = true;
      }
    }
    CHECK(found && seen == value);
  }
  for (const tables::NonContextEntry& e : chip.non_context->entries) CHECK(!gpu.written(e.offset, 3));   // LPAC

  // Step 15, global.
  CHECK(gpu.peek(g::kRbbmInterfaceHangIntCntl) == 0x40cfffff && gpu.peek(g::kRbbmSliceInterfaceHangIntCntl) == 0x40000000);
  // Steps 9, 16, 17 on the GMU.
  CHECK(rig.gmu.peek(rig.gmu_byte(g::kGmuCxGmuPowerCounterSelectXoclk1)) == 4);
  CHECK(rig.gmu.peek(rig.gmu_byte(g::kGpuGmuAoGpuCxBusyMask)) == 0xff000000u);
  CHECK(rig.gmu.peek(rig.gmu_byte(g::kGmuCxGmuPowerCounterSelectXoclk0)) == 0xabcd1220);
  CHECK(rig.gmu.peek(rig.gmu_byte(g::kGmuCxGmuPowerCounterEnable)) == 1);
  // Step 18 after 15, with its entry count.
  CHECK(first_write(log, g::kRbbmSliceInterfaceHangIntCntl) < protect_at);
  uint32_t nonzero = 0;
  for (const uint32_t e : chip.protect->entries) nonzero += e != 0;
  CHECK(report.protect_entries == nonzero);
  // Step 19 through BR only.
  CHECK(gpu.peek(g::kRbContextSwitchGmemSaveRestoreEnable, 1) == 1 && !gpu.written(g::kRbContextSwitchGmemSaveRestoreEnable, 0));
  CHECK(first_write(log, g::kCpProtectPipe.at(15)) < first_write(log, g::kRbContextSwitchGmemSaveRestoreEnable));
  // Step 20 per pipe; LPAC and the global copy untouched.
  for (const Pipe pipe : kCpPipes) {
    const uint32_t p = static_cast<uint32_t>(pipe);
    CHECK(gpu.peek(g::kCpAprivCntlPipe, p) == (pipe == Pipe::Br ? 0x6fu : 0x0fu));
    CHECK(gpu.peek(g::kCpInterruptStatusMaskPipe, p) == cp_interrupt_pipe_mask(chip, pipe));
    CHECK(gpu.peek(g::kCpHwFaultStatusMaskPipe, p) == 0x77f);
  }
  CHECK(!gpu.written(g::kCpAprivCntlPipe, 3) && !gpu.written(g::kCpAprivCntlPipe, 0) && !gpu.written(g::kCpInterruptStatusMaskPipe, 0));
  CHECK(gpu.peek(g::kCpInterruptStatusMaskPipe, 2) == (is_a850_family(chip) ? 0x07683f7fu : 0x07e83f7fu));
  CHECK(kAprivBr == (g::kCpAprivCntlPipe_Icache.place(1) | g::kCpAprivCntlPipe_Rbfetch.place(1) | g::kCpAprivCntlPipe_Rbprivlevel.place(1) |
                     g::kCpAprivCntlPipe_Rbrpwb.place(1) | g::kCpAprivCntlPipe_Cdread.place(1) | g::kCpAprivCntlPipe_Cdwrite.place(1)));
  // Step 21: the interrupt masks, global, last.
  CHECK(gpu.peek(g::kCpInterruptStatusMaskGlobal) == 0x007f007f && gpu.peek(g::kRbbmInt0Mask) == 0x33d283c2);
  CHECK(!log.empty() && log.back().reg == g::kRbbmInt0Mask && log.back().aperture == 0);
  CHECK(gpu.aperture() == 0);
}

// Slice 0 fused off: the global view (and so every "cleared" write) carries the first enabled slice; nothing becomes a per-slice access.
void test_hw_init_partial_slices() {
  const ChipInfo& chip = *find_chip(0x44050a01);
  Rig rig(chip);
  CHECK(rig.aperture.set_slice_mask(0x6));
  HwInitReport report;
  CHECK(program_hw_registers(rig.aperture, rig.map, chip, HwInitRegisters{}, &report) == HwInitError::None);
  CHECK(rig.gpu.aperture() == (1u << 16));
  for (const uint32_t value : rig.gpu.aperture_writes()) CHECK((value & (1u << 23)) == 0);
  CHECK(rig.gpu.peek(g::kRbbmInt0Mask) == 0x33d283c2);
}

}  // namespace

int main() {
  test_ubwc_values();
  test_ubwc_pipes();
  for (const ChipInfo& chip : chip_catalog()) {
    test_protect(chip);
    test_hw_init(chip);
  }
  test_protect_refusals();
  test_hw_init_partial_slices();
  if (g_failed) {
    printf("AdrenoA8xxHwInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxHwInitTest: all passed\n");
  return 0;
}
