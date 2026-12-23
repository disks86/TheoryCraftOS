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

// AGP on the R300 and R400 groups (docs/Hardware/AMD/R300.PowerAgp.md section 7): the `agpmode` option and when AGP is used at all, the
// negotiation through RadeonKmsCore's AmdRadeonAgp (capability word with the chip's AGP_STATUS on R300/R350/RV350, the default rate,
// the quirk table, a requested rate, the mode word, the bridge's aperture as the GART window), the fall-back to the chip's own GART when
// anything fails, and the negotiation again on resume.
//
// The bridge (the host bridge's AGP GART) is the platform's, reached through amd_radeon::IAmdRadeonAgpBridge. This OS has no driver
// for any AGP host bridge yet, so in practice the bridge is absent and the card runs with its PCI or PCIE GART, which is also the
// reference driver's default (agpmode -1). See the status file.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAgp.hpp"

namespace hardware::amd_r300 {

// 7.1: the option as the reference accepts it: -1, 0, 1, 2, 4, 8; anything else becomes 0. The default is -1 (AGP off).
constexpr int32_t kAgpModeDefault = -1;
constexpr int32_t agp_mode_option(int32_t raw) {
  return (raw == -1 || raw == 0 || raw == 1 || raw == 2 || raw == 4 || raw == 8) ? raw : 0;
}
// Whether the option lets an AGP card run as AGP (BusFacts::agp_requested).
constexpr bool agp_option_requests_agp(int32_t option) { return agp_mode_option(option) != -1; }
// The bus facts for the fall-back after a failed negotiation: the same card with AGP not requested (PCI or PCIE GART, 7.1).
BusFacts agp_fallback_bus(const BusFacts& bus);

class AmdR300Agp {
 public:
  // `bridge` may be null (no AGP bridge driver on this platform).
  AmdR300Agp(AmdR300Access& access, amd_radeon::IAmdRadeonAgpBridge* bridge) : access_(access), bridge_(bridge) {}
  AmdR300Agp(const AmdR300Agp&) = delete;
  AmdR300Agp& operator=(const AmdR300Agp&) = delete;

  // 7.2 steps 1 to 7. On Ok `inputs` receives the aperture (agp_base, agp_size) for the sizing and the MC program of 9.2, and mode()
  // the negotiated rate for the display bandwidth. Anything else: the bridge is released and the caller re-identifies the chip with
  // agp_fallback_bus() and runs its own GART. NoBridge when `bridge` is null.
  [[nodiscard]] amd_radeon::AgpStatus start(int32_t option, MemoryInputs* inputs);
  // 7.2 last line: the negotiation again on resume (the bridge enabled with the same mode). NotEnabled when start() did not succeed.
  [[nodiscard]] amd_radeon::AgpStatus resume();
  // Releases the bridge (driver unload).
  void stop();

  bool enabled() const { return enabled_; }
  // The negotiated rate (1, 2, 4 or 8), 0 when AGP is not in use.
  uint32_t mode() const { return enabled_ ? setup_.rate : 0; }
  const amd_radeon::AgpSetup& setup() const { return setup_; }

 private:
  AmdR300Access& access_;
  amd_radeon::IAmdRadeonAgpBridge* bridge_;
  amd_radeon::AgpSetup setup_;
  int32_t option_ = kAgpModeDefault;
  bool enabled_ = false;
};

}  // namespace hardware::amd_r300
