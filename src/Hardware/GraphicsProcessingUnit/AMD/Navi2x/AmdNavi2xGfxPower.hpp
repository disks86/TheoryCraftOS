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

// Graphics power gating of GC 10.3 (docs/Hardware/AMD/Navi2x.md 15.3, 15.4, 7.3):
//   - on the APUs with the GFX PG feature (Van Gogh, Rembrandt, GC 10.3.6, GC 10.3.7): gate = in RLC safe mode set
//     RLC_PG_CNTL.GFX_POWER_GATING_ENABLE and write RLC_PG_DELAY_3 = 0x4E20 (the CGCG-active-before-CGPG hysteresis), leave safe mode,
//     then allow GFXOFF; un-gate = disallow GFXOFF first, then clear GFX_POWER_GATING_ENABLE in safe mode;
//   - on the discrete chips: gate and un-gate are the GFXOFF vote alone (the SMU powers the graphics core off).
// The GFXOFF vote is the SMU's (IGfxoffControl). The object is also the Van Gogh shutdown hook of the command processor (7.3: un-gate
// before the queues are disabled).
//
// Locking: one mutex orders gate and un-gate requests; the safe-mode lock of AmdNavi2xGfx is taken inside it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kRlcPgDelay3Apu = 0x4E20;   // 200 us in reference-clock cycles; the APU RLC firmware takes 16 bits

// The SMU's GFXOFF vote (15.4, 15.6).
class IGfxoffControl {
 public:
  [[nodiscard]] virtual bool set_gfxoff_allowed(bool allow) = 0;

 protected:
  constexpr IGfxoffControl() = default;
  ~IGfxoffControl() = default;
};

enum class PowerGatingStatus : uint8_t {
  kOk,
  kNotSupported,     // the chip (or a virtual function) has no graphics power gating
  kSafeModeTimeout,  // the RLC did not enter safe mode
  kDeviceLost,
  kSmuRefused,       // the GFXOFF vote was refused
};
const char* power_gating_status_name(PowerGatingStatus status);

class AmdNavi2xGfxPower final : public ICpShutdownHooks {
 public:
  AmdNavi2xGfxPower(AmdNavi2xGfx& gfx, IGfxoffControl& gfxoff, bool virtual_function = false)
      : gfx_(gfx), gfxoff_(gfxoff), virtual_function_(virtual_function) {}
  AmdNavi2xGfxPower(const AmdNavi2xGfxPower&) = delete;
  AmdNavi2xGfxPower& operator=(const AmdNavi2xGfxPower&) = delete;

  // Whether the RLC power-gating sequence applies (the GFX PG flag of 15.3; never on a virtual function).
  bool rlc_power_gating() const;
  [[nodiscard]] PowerGatingStatus set_gating(bool gate);
  bool gated() const { return gated_; }

  // ICpShutdownHooks: un-gate before the command processor's queues are disabled.
  [[nodiscard]] bool ungate_power() override { return set_gating(false) == PowerGatingStatus::kOk; }

 private:
  AmdNavi2xGfx& gfx_;
  IGfxoffControl& gfxoff_;
  bool virtual_function_;
  bool gated_ = false;
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_navi2x
