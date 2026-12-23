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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GtSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemQuirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen8 {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// Accesses go through the uncore's checked path (the Cherryview GT FIFO is drained before each write); the wells are held around the whole
// sequence so they never sleep in between.
[[nodiscard]] MemStatus read(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t* value) {
  if (!uncore.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  if (*value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

[[nodiscard]] MemStatus write(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t value) {
  return uncore.write32(offset, value) ? MemStatus::Ok : MemStatus::NoWake;
}

// One read-modify-write: clear `clear`, set `set`.
[[nodiscard]] MemStatus modify(intel_mem::IntelMemUncore& uncore, uint32_t offset, uint32_t clear, uint32_t set) {
  uint32_t value = 0;
  const MemStatus s = read(uncore, offset, &value);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return write(uncore, offset, (value & ~clear) | set);
}

// Holds every well of the GT for the scope.
class AllWells {
 public:
  explicit AllWells(intel_mem::IntelMemUncore& uncore) : uncore_(uncore), mask_(uncore.forcewake().domains()) {
    ok_ = mask_ == 0 || uncore_.forcewake().get(mask_) == intel_mem::ForcewakeStatus::Ok;
  }
  ~AllWells() {
    if (ok_ && mask_ != 0) uncore_.forcewake().put(mask_);
  }
  AllWells(const AllWells&) = delete;
  AllWells& operator=(const AllWells&) = delete;
  bool ok() const { return ok_; }

 private:
  intel_mem::IntelMemUncore& uncore_;
  intel_mem::DomainMask mask_;
  bool ok_ = false;
};

}  // namespace

Gen8L3Credits gen8_l3_credits(Gen8Platform platform) {
  return platform == Gen8Platform::Cherryview ? Gen8L3Credits{38, 2} : Gen8L3Credits{30, 2};
}

MemStatus IntelGen8GtSetup::program_l3_credits(intel_mem::IntelMemUncore& uncore, Gen8L3Credits credits) {
  if (credits.general > 62 || credits.high > 62) [[unlikely]] return MemStatus::BadArgument;   // 5-bit fields of half the credits
  if ((credits.general & 1) != 0 || (credits.high & 1) != 0) [[unlikely]] return MemStatus::BadArgument;   // programmed in pairs
  uint32_t misc = 0;
  MemStatus s = read(uncore, reg::kGen7Misccpctl, &misc);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if ((s = write(uncore, reg::kGen7Misccpctl, misc & ~hw::kMisccpctlDopClockGateEnable)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t value = 0;
  s = read(uncore, reg::kGen8L3sqcreg1, &value);
  if (s == MemStatus::Ok) {
    const uint32_t bits = ((credits.general / 2) << hw::kL3sqcreg1GeneralShift) | ((credits.high / 2) << hw::kL3sqcreg1HighShift);
    s = write(uncore, reg::kGen8L3sqcreg1, (value & ~hw::kL3sqcreg1CreditsMask) | bits);
  }
  if (s == MemStatus::Ok) s = read(uncore, reg::kGen8L3sqcreg1, &value);   // the read-back of 7.5 posts the write
  if (s == MemStatus::Ok) uncore.time().delay_us(1);
  // DOP clock gating is restored on every path, a failed one included.
  const MemStatus restore = write(uncore, reg::kGen7Misccpctl, misc);
  return s != MemStatus::Ok ? s : restore;
}

MemStatus IntelGen8GtSetup::apply(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, bool edram) {
  AllWells wells(uncore);
  if (!wells.ok()) [[unlikely]] return MemStatus::NoWake;
  MemStatus s = MemStatus::Ok;
  const bool chv = device.platform == Gen8Platform::Cherryview;
  if (!chv && edram) {   // 7.1
    s = modify(uncore, reg::kHswIdicr, 0, hw::kIdicrHashMaskEdram);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  const uint32_t ff_clear = hw::kFfThreadModeDsRefCountFfme | hw::kFfThreadModeVsRefCountFfme;
  if (!chv) {   // 7.3
    if ((s = modify(uncore, reg::kGamEcochk, 0, hw::kGamEcochkSolVfArbitration)) != MemStatus::Ok) [[unlikely]] return s;
    if ((s = modify(uncore, hw::kFfThreadMode, ff_clear, 0)) != MemStatus::Ok) [[unlikely]] return s;
    if ((s = write(uncore, hw::kRcsPsmiCtl, hw::kPsmiSemaIdleMsgDisableSet)) != MemStatus::Ok) [[unlikely]] return s;
    if ((s = modify(uncore, reg::kGen8Ucgctl6, 0, hw::kUcgctl6SdeClockGateDisable)) != MemStatus::Ok) [[unlikely]] return s;
    if ((s = program_l3_credits(uncore, gen8_l3_credits(device.platform))) != MemStatus::Ok) [[unlikely]] return s;
    return modify(uncore, reg::kGen6Ucgctl1, 0, hw::kUcgctl1EuTcClockGateDisable);
  }
  // 7.4
  if ((s = modify(uncore, hw::kFfThreadMode, ff_clear, 0)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = write(uncore, hw::kRcsPsmiCtl, hw::kPsmiSemaIdleMsgDisableSet)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = modify(uncore, reg::kGen6Ucgctl1, 0, hw::kUcgctl1CsClockGateDisable)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = modify(uncore, reg::kGen8Ucgctl6, 0, hw::kUcgctl6SdeClockGateDisable)) != MemStatus::Ok) [[unlikely]] return s;
  return program_l3_credits(uncore, gen8_l3_credits(device.platform));
}

MemStatus IntelGen8GtSetup::apply_gtt_part(intel_mem::IntelMemUncore& uncore) {
  const MemStatus s = intel_mem::IntelMemQuirks::apply_gtt_workarounds(uncore, false, false);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return intel_mem::IntelMemPat::program(uncore, nullptr);
}

}  // namespace hardware::intel_gen8
