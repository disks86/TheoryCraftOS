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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBaco.hpp"

namespace hardware::amd_polaris {
namespace {

template <uint64_t N>
ArrayView<const BacoOp> view(const BacoOp (&table)[N]) {
  return ArrayView<const BacoOp>(table, N);
}

bool wait_baco(AmdPolarisAccess& access, uint32_t index, uint32_t mask, uint32_t value) {
  for (uint32_t i = 0; i < kBacoWaitPolls; ++i) {
    if ((access.read(index) & mask) == value) return true;
    access.time().delay_us(kBacoWaitIntervalUs);
  }
  return false;
}

// Command register write with the status half zero, so that no RW1C status bit is cleared by accident.
void set_bus_master(IPolarisPciConfig& config, bool on) {
  const uint32_t command = config.read32(kPciCommand) & 0xFFFFu;
  config.write32(kPciCommand, on ? (command | kPciCommandBusMaster) : (command & ~kPciCommandBusMaster));
}

}  // namespace

ResetMethod reset_method(Chip chip, bool baco_ok, ResetMethodOverride forced) {
  if (chip_info(chip).apu) return ResetMethod::None;
  if (forced == ResetMethodOverride::Baco) return ResetMethod::Baco;
  if (forced == ResetMethodOverride::Legacy) return ResetMethod::PciConfig;
  switch (chip) {
    case Chip::Topaz: case Chip::Tonga: case Chip::Fiji: case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12:
      return baco_ok ? ResetMethod::Baco : ResetMethod::PciConfig;
    default: return ResetMethod::PciConfig;
  }
}

bool baco_supported(AmdPolarisAccess& access, uint32_t caps) {
  if (access.info().apu || (caps & kPowerPlayCapBaco) == 0) return false;
  return (access.read(reg::kCcBifBxFusestrap0) & kBifPxCapable) != 0;
}

bool in_baco(AmdPolarisAccess& access) { return (access.read(kBacoCntl) & kBacoCntlMode) != 0; }

bool baco_sequence(Chip chip, BacoSequence* out) {
  BacoSequence s;
  const auto add = [&s](ArrayView<const BacoOp> table) { s.prepare[s.prepare_count++] = table; };
  switch (chip) {
    case Chip::Topaz:
      add(view(kBacoTongaGpioTblIceland));
      add(view(kBacoTongaEnableFbReqRejTbl));
      add(view(kBacoTongaUseBclkTbl));
      add(view(kBacoTongaTurnOffPllsTbl));
      s.enter = view(kBacoTongaEnterBacoTbl);
      s.exit = view(kBacoTongaExitBacoTblIceland);
      s.clean = view(kBacoTongaCleanBacoTblIceland);
      break;
    case Chip::Tonga:
      add(view(kBacoTongaGpioTbl));
      add(view(kBacoTongaEnableFbReqRejTbl));
      add(view(kBacoTongaUseBclkTbl));
      add(view(kBacoTongaTurnOffPllsTbl));
      s.enter = view(kBacoTongaEnterBacoTbl);
      s.exit = view(kBacoTongaExitBacoTbl);
      s.clean = view(kBacoTongaCleanBacoTbl);
      break;
    case Chip::Fiji:
      add(view(kBacoFijiGpioTbl));
      add(view(kBacoFijiEnableFbReqRejTbl));
      add(view(kBacoFijiUseBclkTbl));
      add(view(kBacoFijiTurnOffPllsTbl));
      add(view(kBacoFijiClkReqBTbl));
      s.enter = view(kBacoFijiEnterBacoTbl);
      s.exit = view(kBacoFijiExitBacoTbl);
      s.clean = view(kBacoFijiCleanBacoTbl);
      break;
    case Chip::Polaris10: case Chip::Polaris11: case Chip::Polaris12: case Chip::VegaM: {
      const bool vegam = chip == Chip::VegaM;
      add(view(kBacoPolarisGpioTbl));
      add(view(kBacoPolarisEnableFbReqRejTbl));
      add(vegam ? view(kBacoPolarisUseBclkTblVg) : view(kBacoPolarisUseBclkTbl));
      add(vegam ? view(kBacoPolarisTurnOffPllsTblVg) : view(kBacoPolarisTurnOffPllsTbl));
      add(view(kBacoPolarisClkReqBTbl));
      s.enter = view(kBacoPolarisEnterBacoTbl);
      s.exit = view(kBacoPolarisExitBacoTbl);
      s.clean = view(kBacoPolarisCleanBacoTbl);
      break;
    }
    default: return false;
  }
  *out = s;
  return true;
}

bool run_baco_table(AmdPolarisAccess& access, ArrayView<const BacoOp> table) {
  uint32_t last = 0;   // a row without a register (the generator writes 0) reuses the last one named
  for (const BacoOp& op : table) {
    const uint32_t index = op.reg ? op.reg : last;
    if (op.reg) last = op.reg;
    switch (op.kind) {
      case BacoOpKind::Write: access.write(index, op.value << op.shift); break;
      case BacoOpKind::Modify: access.write(index, (access.read(index) & ~op.mask) | (op.value << op.shift)); break;
      case BacoOpKind::Wait:
        if (!wait_baco(access, index, op.mask, op.value)) [[unlikely]] return false;
        break;
      case BacoOpKind::Delay: access.time().delay_us(op.value); break;
    }
  }
  return true;
}

const char* baco_status_name(BacoStatus status) {
  switch (status) {
    case BacoStatus::Done: return "done";
    case BacoStatus::NoTables: return "no BACO on this chip";
    case BacoStatus::EntryFailed: return "BACO entry failed";
    case BacoStatus::ExitFailed: return "BACO exit failed";
    case BacoStatus::CleanFailed: return "BIOS scratch clean failed";
  }
  return "?";
}

BacoStatus baco_enter(AmdPolarisAccess& access) {
  BacoSequence s;
  if (!baco_sequence(access.info().chip, &s)) [[unlikely]] return BacoStatus::NoTables;
  if (in_baco(access)) return BacoStatus::Done;
  for (uint32_t i = 0; i < s.prepare_count; ++i) (void)run_baco_table(access, s.prepare[i]);   // results ignored (15.6 step 5)
  return run_baco_table(access, s.enter) ? BacoStatus::Done : BacoStatus::EntryFailed;
}

BacoStatus baco_exit(AmdPolarisAccess& access) {
  BacoSequence s;
  if (!baco_sequence(access.info().chip, &s)) [[unlikely]] return BacoStatus::NoTables;
  if (!in_baco(access)) return BacoStatus::Done;
  if (!run_baco_table(access, s.exit)) [[unlikely]] return BacoStatus::ExitFailed;
  return run_baco_table(access, s.clean) ? BacoStatus::Done : BacoStatus::CleanFailed;
}

BacoStatus baco_reset(AmdPolarisAccess& access) {
  const BacoStatus entered = baco_enter(access);
  if (entered != BacoStatus::Done) [[unlikely]] return entered;
  access.time().delay_us(kBacoRegulatorDelayUs);
  return baco_exit(access);
}

bool pci_config_reset(AmdPolarisAccess& access, IPolarisPciConfig& config) {
  const uint32_t scratch3 = kBiosScratch0 + 3;
  access.update(scratch3, kAsicGuiEngineHung, kAsicGuiEngineHung);
  set_bus_master(config, false);
  config.write32(kPciConfigReset, kPciConfigResetValue);
  access.time().delay_us(kPciConfigResetDelayUs);
  bool alive = false;
  for (uint64_t i = 0; i < kUsecTimeout; ++i) {
    if (config_memsize_valid(access.read(reg::kConfigMemsize))) {
      alive = true;
      break;
    }
    access.time().delay_us(1);
  }
  if (alive) set_bus_master(config, true);
  access.update(scratch3, kAsicGuiEngineHung, 0);
  return alive;
}

}  // namespace hardware::amd_polaris
