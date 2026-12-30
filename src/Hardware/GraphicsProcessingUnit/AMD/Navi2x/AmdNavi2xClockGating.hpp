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

// Graphics and SDMA clock gating of GC 10.3 (docs/Hardware/AMD/Navi2x.md 15.3, 15.4, 8; the GFX10 sequences of Navi1x.md 15.4 at the
// GFX10.3 register locations):
//   - one graphics update, inside RLC safe mode: enabling runs fine-grain (FGCG), medium-grain (MGCG with MGLS, CP and RLC light sleep),
//     3D coarse-grain and coarse-grain (CGCG / CGLS), then sets the four idle interrupts of CP_INT_CNTL_RING0; disabling runs the reverse
//     order and clears them. Each step runs only when its feature flag (15.3) is set; the GFX10.1 medium-grain workaround does not apply;
//   - SDMA medium-grain clock gating (SDMA0_CLK_CTRL soft overrides) and light sleep (SDMA0_POWER_CNTL.MEM_POWER_OVERRIDE) per instance,
//     gated by the SDMA firmware versions of section 8.
// Every register is read, changed and written back only when the value changed (the CGTT_*_CLK_CTRL writes of the medium-grain step are
// plain writes, as Navi1x.md 15.4 step 1 says). On a virtual function of Navi 21 the reference clears every gating flag (15.3): the
// caller passes the flags it computed (gating_flags()).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"

namespace hardware::amd_navi2x {

// 15.3: the clock-gating flags in force: the chip's, or none on a Navi 21 virtual function.
uint32_t clock_gating_flags(const ChipInfo& chip, bool virtual_function);
uint32_t power_gating_flags(const ChipInfo& chip, bool virtual_function);

// Values of Navi1x.md 15.4.
inline constexpr uint32_t kCgttBlockGatingOff = 0xFF000000u;   // CGTT_WD/VGT/IA_CLK_CTRL: gating kept off in those blocks
inline constexpr uint32_t kCgcgIdleThreshold = 0x36;
inline constexpr uint32_t kCglsRepCompansatDelay = 0xF;
inline constexpr uint32_t kWptrPollFrequency = 0x100, kWptrIdlePollCount = 0x90;

// The bits of RLC_CGTT_MGCG_OVERRIDE the medium-grain step clears (enable) or sets (disable), without the fine-grain bit, which only the
// FGCG step and the medium-grain step of a chip with the FGCG flag touch (15.4: "only when the FGCG feature flag is set").
uint32_t mgcg_override_bits(uint32_t cg_flags);
// The four idle interrupts of CP_INT_CNTL_RING0 (CNTX_BUSY, CNTX_EMPTY, CMP_BUSY, GFX_IDLE).
uint32_t idle_interrupt_bits();

class AmdNavi2xClockGating {
 public:
  AmdNavi2xClockGating(AmdNavi2xGfx& gfx, uint32_t cg_flags) : gfx_(gfx), flags_(cg_flags) {}
  AmdNavi2xClockGating(const AmdNavi2xClockGating&) = delete;
  AmdNavi2xClockGating& operator=(const AmdNavi2xClockGating&) = delete;

  uint32_t flags() const { return flags_; }
  // Whether any graphics clock-gating feature is set (the update is then a no-op that writes nothing).
  bool any_gfx() const;

  // The whole graphics update. kSafeModeTimeout / kDeviceLost: safe mode could not be entered and nothing was changed.
  [[nodiscard]] GfxStatus set_gfx(bool enable);
  bool gfx_enabled() const { return gfx_enabled_; }

  // The steps, exposed for the tests (each must run inside safe mode).
  void fine_grain(bool enable);
  void medium_grain(bool enable);
  void coarse_grain_3d(bool enable);
  void coarse_grain(bool enable);
  void idle_interrupts(bool enable);

 private:
  // Read-modify-write: clears `clear`, sets `set`, writes only on change.
  void change(const reg::Reg& r, uint32_t clear, uint32_t set);

  AmdNavi2xGfx& gfx_;
  uint32_t flags_;
  bool gfx_enabled_ = false;
};

// --- SDMA (15.3, 15.4, 8, 16)

// The firmware gates of section 8 are sdma_mgcg_allowed() and sdma_ls_allowed() (AmdNavi2xChip.hpp).

// The SDMA0_CLK_CTRL soft overrides the medium-grain step clears to gate and sets to un-gate: SOFT_OVERRIDE0..4 and SOFT_OVERRIDER_REG,
// the override fields the KernelRegisters companion lists for SDMA 5.2 (bits 31:26).
uint32_t sdma_clock_override_bits();

enum class SdmaGatingStatus : uint8_t {
  kOk,
  kNotSupported,   // the flag is not set for the chip, or the firmware is too old: nothing was written (and gating stays off)
  kDeviceLost,
  kBadInstance,
};

class AmdNavi2xSdmaGating {
 public:
  AmdNavi2xSdmaGating(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& identity, uint32_t cg_flags, uint32_t firmware_version)
      : mmio_(mmio), id_(identity), flags_(cg_flags), firmware_(firmware_version) {}

  void set_firmware_version(uint32_t version) { firmware_ = version; }

  // Every instance of the chip. Enabling a feature the flags or the firmware do not allow writes nothing and answers kNotSupported;
  // disabling always writes (it is safe on every firmware).
  [[nodiscard]] SdmaGatingStatus set_clock_gating(bool enable);
  [[nodiscard]] SdmaGatingStatus set_light_sleep(bool enable);

 private:
  [[nodiscard]] SdmaGatingStatus change_all(const reg::Reg& r, uint32_t clear, uint32_t set);

  amd_core::AmdCoreMmio& mmio_;
  const Navi2xIdentity& id_;
  uint32_t flags_;
  uint32_t firmware_;
};

}  // namespace hardware::amd_navi2x
