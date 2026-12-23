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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfxPower.hpp"

namespace hardware::amd_navi2x {

namespace gc = reg::gc;

const char* power_gating_status_name(PowerGatingStatus status) {
  switch (status) {
    case PowerGatingStatus::kOk: return "ok";
    case PowerGatingStatus::kNotSupported: return "not supported";
    case PowerGatingStatus::kSafeModeTimeout: return "safe-mode timeout";
    case PowerGatingStatus::kDeviceLost: return "device lost";
    case PowerGatingStatus::kSmuRefused: return "SMU refused";
  }
  return "unknown";
}

bool AmdNavi2xGfxPower::rlc_power_gating() const { return !virtual_function_ && (gfx_.chip().pg_flags & kPgGfx) != 0; }

PowerGatingStatus AmdNavi2xGfxPower::set_gating(bool gate) {
  if (virtual_function_) [[unlikely]] return PowerGatingStatus::kNotSupported;
  kernel::ScopedMutex guard(lock_);
  // Discrete chips: the GFXOFF vote is all there is.
  if (!rlc_power_gating()) {
    if (!gfxoff_.set_gfxoff_allowed(gate)) [[unlikely]] return PowerGatingStatus::kSmuRefused;
    gated_ = gate;
    return PowerGatingStatus::kOk;
  }
  // Un-gate: GFXOFF disallowed before the RLC power gating is turned off.
  if (!gate && !gfxoff_.set_gfxoff_allowed(false)) [[unlikely]] return PowerGatingStatus::kSmuRefused;
  {
    AmdNavi2xGfx::SafeMode safe(gfx_, true);
    if (safe.status() != GfxStatus::kOk) [[unlikely]] {
      return safe.status() == GfxStatus::kDeviceLost ? PowerGatingStatus::kDeviceLost : PowerGatingStatus::kSafeModeTimeout;
    }
    const uint32_t bit = gc::kRlcPgCntl_GfxPowerGatingEnable.mask();
    gfx_.update(gc::kRlcPgCntl, bit, gate ? bit : 0);
    if (gate) gfx_.write(gc::kRlcPgDelay3, kRlcPgDelay3Apu);
  }   // safe mode left here
  gated_ = gate;
  // Gate: GFXOFF allowed once the RLC gating is armed.
  if (gate && !gfxoff_.set_gfxoff_allowed(true)) [[unlikely]] return PowerGatingStatus::kSmuRefused;
  return PowerGatingStatus::kOk;
}

}  // namespace hardware::amd_navi2x
