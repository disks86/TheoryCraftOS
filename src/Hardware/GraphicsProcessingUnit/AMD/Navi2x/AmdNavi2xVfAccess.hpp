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

// Register access of a GC 10.3 virtual function (docs/Hardware/AMD/Navi2x.md 6 and 7.6; AmdgpuCore.md 6.7): every access is routed by
// AmdgpuCore's table (direct, through the RLC, or through the KIQ in runtime mode), and the RLC path ("RLCG") is AmdgpuCore's protocol
// with the GC 10.3 registers: on GC 10.3.0 (Navi 21, the GFX10.3 part with SR-IOV) the spare interrupt that rings the RLC is
// RLC_SPARE_INT_0 (MMIO 0x3B294) instead of the GFX10.1 RLC_SPARE_INT. The registers are resolved from the discovered GC bases and
// checked against the unit's own register table before the object is usable. A bare-metal function takes the direct path for
// everything and never touches the RLC.
//
// Locking: AmdCoreRlcg holds its own mutex across an exchange; the KIQ path is AmdCoreKiq's. Thread context only (both sleep).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

enum class VfAccessStatus : uint8_t {
  kOk,
  kNoRlc,        // the route asks for the RLC but this function has no usable RLCG interface
  kNoKiq,        // the route asks for the KIQ (runtime mode) but none was given
  kRlcFailed,    // the RLC exchange failed (time-out or an error status)
  kKiqFailed,    // the KIQ request failed
  kBadRequest,   // a register beyond the RLC's 20-bit offset
};
const char* vf_access_status_name(VfAccessStatus status);

struct VfAccessConfig {
  uint32_t caps = 0;               // AmdgpuCore's capability word (sriov_cap)
  uint32_t features = 0;           // the host's register-access feature word (reg_access_feature)
  bool host_supports_rlcg = false;
};

class AmdNavi2xVfAccess {
 public:
  // `gfx` gives the GC bases and the GC version (from its ChipInfo); `kiq` may be null until the KIQ runs.
  AmdNavi2xVfAccess(AmdNavi2xGfx& gfx, amd_core::IpVersion gc, const VfAccessConfig& config, amd_core::AmdCoreKiq* kiq = nullptr);
  AmdNavi2xVfAccess(const AmdNavi2xVfAccess&) = delete;
  AmdNavi2xVfAccess& operator=(const AmdNavi2xVfAccess&) = delete;

  // The RLCG registers resolved for this GC (present only on a VF whose host supports RLCG and whose registers matched the table).
  bool rlcg_available() const { return rlcg_.has_value(); }
  const amd_core::RlcgRegisters& rlcg_registers() const { return registers_; }
  void set_kiq(amd_core::AmdCoreKiq* kiq) { kiq_ = kiq; }
  void set_caps(uint32_t caps) { config_.caps = caps; }   // exclusive access taken or given back

  // The path an access takes (AmdgpuCore's table).
  amd_core::VfRoute route(amd_core::RegisterClass register_class, bool write, bool marked_for_rlc) const;
  // A write (dword index): directly, through the RLC with the route's command, or through the KIQ.
  [[nodiscard]] VfAccessStatus write(uint32_t reg, uint32_t value, amd_core::RegisterClass register_class, bool marked_for_rlc = false);
  [[nodiscard]] VfAccessStatus read(uint32_t reg, uint32_t* value, amd_core::RegisterClass register_class);

 private:
  AmdNavi2xGfx& gfx_;
  VfAccessConfig config_;
  amd_core::RlcInterface interface_ = amd_core::RlcInterface::kNone;
  amd_core::RlcgRegisters registers_;
  Optional<amd_core::AmdCoreRlcg> rlcg_;
  amd_core::AmdCoreKiq* kiq_;
};

}  // namespace hardware::amd_navi2x
