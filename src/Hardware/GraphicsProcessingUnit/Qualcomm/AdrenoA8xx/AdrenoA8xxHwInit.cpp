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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxHwInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {
namespace {

// Checks the table before anything is written: the slot count, and that it has a last (non-zero) entry.
HwInitError check_protect(const tables::ProtectTable& table, uint32_t* last) {
  if (table.entries.size() > kProtectGlobalSlots) [[unlikely]] return HwInitError::ProtectTooLarge;
  *last = 0;
  for (const uint32_t entry : table.entries) *last = entry != 0 ? entry : *last;
  if (*last == 0) [[unlikely]] return HwInitError::ProtectEmpty;
  return HwInitError::None;
}

}  // namespace

const char* hw_init_error_name(HwInitError error) {
  switch (error) {
    case HwInitError::None: return "none";
    case HwInitError::ProtectTooLarge: return "protect table larger than CP_PROTECT_GLOBAL";
    case HwInitError::ProtectEmpty: return "protect table without entries";
  }
  return "?";
}

HwInitError program_protect(AdrenoA8xxAperture::Scope& scope, const tables::ProtectTable& table, uint32_t* entries_written) {
  using namespace reg::gpu;
  uint32_t last = 0;
  const HwInitError checked = check_protect(table, &last);
  if (checked != HwInitError::None) [[unlikely]] return checked;
  // 1. The control value through BR and BV.
  for (const Pipe pipe : {Pipe::Br, Pipe::Bv}) {
    scope.select(pipe);
    scope.write(kCpProtectCntlPipe, kProtectCntlPipe);
  }
  // 2. Every non-zero entry in the global table.
  scope.clear();
  uint32_t written = 0;
  for (uint32_t i = 0; i < table.entries.size(); ++i) {
    if (table.entries[i] == 0) continue;
    scope.write(kCpProtectGlobal.at(i), table.entries[i]);
    ++written;
  }
  // 3. The last entry in each pipe's slot 15, where LAST_SPAN_INF_RANGE extends it to the end of the register space.
  for (const Pipe pipe : {Pipe::Br, Pipe::Bv}) {
    scope.select(pipe);
    scope.write(kCpProtectPipe.at(kProtectPipeLastSlot), last);
  }
  scope.clear();
  if (entries_written) *entries_written = written;
  return HwInitError::None;
}

HwInitError program_hw_registers(AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu, const ChipInfo& chip,
                                 const HwInitRegisters& values, HwInitReport* report) {
  using namespace reg::gpu;
  *report = HwInitReport{};
  uint32_t last_protect = 0;
  const HwInitError protect_ok = check_protect(*chip.protect, &last_protect);
  if (protect_ok != HwInitError::None) [[unlikely]] return protect_ok;

  AdrenoA8xxAperture::Scope scope(aperture);
  // 2. The global view.
  scope.clear();
  // 3. Release a bus halt left by recovery; each write is read back so it lands before the next.
  scope.write(kGbifHalt, 0);
  (void)scope.read(kGbifHalt);
  scope.write(kRbbmGbifHalt, 0);
  (void)scope.read(kRbbmGbifHalt);
  // 4. No trusted memory range.
  scope.write(kRbbmSecvidTsbCntl, 0);
  scope.write64(kRbbmSecvidTsbTrustedBase, 0);
  scope.write(kRbbmSecvidTsbTrustedSize, 0);
  // 5.
  scope.write(kRbbmPerfctrGpuBusyMasked, kPerfctrGpuBusyMasked);
  // 6. GMEM at 64 MiB in the GPU address space.
  scope.write64(kUcheCcheGcGmemRangeMin, values.gmem_base);
  scope.write64(kSpHlsqGcGmemRangeMin, values.gmem_base);
  // 7.
  scope.write64(kUcheTrapBase, values.uche_trap_base);
  scope.write64(kUcheWriteThruBase, values.uche_trap_base);
  scope.write64(kUcheCcheTrapBase, values.uche_trap_base);
  scope.write64(kUcheCcheWriteThruBase, values.uche_trap_base);
  // 8. The counters.
  scope.write(kRbbmPerfctrCntl, 1);
  scope.write(kRbbmSlicePerfctrCntl, 1);
  // 9. GMU power counter 1 counts IFPC entries.
  gmu.gmu_write(kGmuCxGmuPowerCounterSelectXoclk1, kIfpcCountable);
  // 10. CP counter 0 counts always (the kernel's).
  scope.write(kCpPerfctrCpSel.at(0), 1);
  // 11.
  program_ubwc(scope, values.ubwc);
  // 12.
  for (uint32_t i = 0; i < 20; ++i) scope.write(kTpl1BicubicWeightsTable.at(i), kBicubicWeights[i]);
  // 13.
  scope.write(kUcheClientPf, kUcheClientPfValue);
  // 14. The non-context list, pipe by pipe; RB_GC_GMEM_PROTECT waits for step 28.
  for (const Pipe pipe : kNonContextPipes) {
    if (pipe == Pipe::None) scope.clear();
    else scope.select(pipe);
    for (const tables::NonContextEntry& entry : chip.non_context->entries) {
      if ((entry.pipes & pipe_bit(pipe)) == 0) continue;
      if (entry.offset == kRbGcGmemProtect) {
        report->has_gmem_protect = true;
        report->gmem_protect = entry.value;
        continue;
      }
      scope.write(entry.offset, entry.value);
      ++report->non_context_writes;
    }
  }
  scope.clear();
  // 15. Hardware hang detection.
  scope.write(kRbbmInterfaceHangIntCntl, kInterfaceHangIntCntl);
  scope.write(kRbbmSliceInterfaceHangIntCntl, kSliceInterfaceHangIntCntl);
  // 16, 17. The GMU busy counter.
  gmu.gmu_write(kGpuGmuAoGpuCxBusyMask, kCxBusyMask);
  (void)gmu.gmu_update(kGmuCxGmuPowerCounterSelectXoclk0, 0xffu, kBusyCountable);
  gmu.gmu_write(kGmuCxGmuPowerCounterEnable, 1);
  // 18.
  const HwInitError protect = program_protect(scope, *chip.protect, &report->protect_entries);
  if (protect != HwInitError::None) [[unlikely]] return protect;   // (checked above: cannot happen)
  // 19.
  scope.select(Pipe::Br);
  scope.write(kRbContextSwitchGmemSaveRestoreEnable, 1);
  // 20. Per pipe: privileges and the fault masks.
  for (const Pipe pipe : kCpPipes) {
    scope.select(pipe);
    scope.write(kCpAprivCntlPipe, pipe == Pipe::Br ? kAprivBr : kAprivOther);
    scope.write(kCpInterruptStatusMaskPipe, cp_interrupt_pipe_mask(chip, pipe));
    scope.write(kCpHwFaultStatusMaskPipe, kHwFaultPipeMask);
  }
  // 21.
  scope.clear();
  scope.write(kCpInterruptStatusMaskGlobal, kCpInterruptGlobalMask);
  scope.write(kRbbmInt0Mask, kRbbmInterruptMask);
  return HwInitError::None;
}

}  // namespace hardware::adreno_a8xx
