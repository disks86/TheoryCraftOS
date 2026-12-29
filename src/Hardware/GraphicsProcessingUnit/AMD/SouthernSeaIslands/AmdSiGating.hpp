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

// Clock and power gating of the GFX6 / GFX7 blocks (docs/Hardware/AMD/SouthernSeaIslands.md sections 15.1 and 15.2):
//   - the feature flags of 15.2 per chip, in the radeon and the amdgpu set;
//   - graphics medium-grain (MGCG, with CP / RLC light sleep and CGTS) and coarse-grain (CGCG / CGLS) gating, both generations, with the
//     RLC halt / restore around the SERDES commands, the GUI-idle (context busy / empty) interrupt bracket and, on GFX7 with the RLC
//     running, the RLC safe-mode handshake;
//   - the MC (nine registers), DMA (GFX6) / SDMA (GFX7), BIF, HDP and UVD blocks, every register written only when its value changes
//     where the document says so;
//   - VCE 2.0 (GFX7): the initial set-up, dynamic and software modes;
//   - power gating on GFX6 (Cape Verde): the DMA PGFSM set-up and enable, graphics CGPG (RLC_TTOP_D, RLC_PG_CNTL, RLC_AUTO_PG_CTRL) and the
//     always-on CU mask.
// Every flag cleared means the "disable" branch of its block is written (as the drivers do): gating is put into a known state either way.
//
// Order (7.7 step 3 / 15.7): init_power_gating() then init_clock_gating() between the RLC reset and its registers; on the way down
// fini_power_gating() then fini_clock_gating() (disable_gating(), also the reset hook of 15.6).
//
// Threads: one caller at a time (the device's thread); the register access takes its own locks.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiReset.hpp"

namespace hardware::amd_si {

// 15.2 clock-gating features (the RADEON_CG_SUPPORT_* / AMD_CG_SUPPORT_* names).
enum CgFeature : uint32_t {
  kCgGfxMgcg = 1u << 0,
  kCgGfxMgls = 1u << 1,
  kCgGfxCgcg = 1u << 2,
  kCgGfxCgls = 1u << 3,
  kCgGfxCgts = 1u << 4,
  kCgGfxCgtsLs = 1u << 5,
  kCgGfxCpLs = 1u << 6,
  kCgGfxRlcLs = 1u << 7,
  kCgMcLs = 1u << 8,
  kCgMcMgcg = 1u << 9,
  kCgSdmaMgcg = 1u << 10,
  kCgSdmaLs = 1u << 11,
  kCgBifLs = 1u << 12,
  kCgVceMgcg = 1u << 13,
  kCgUvdMgcg = 1u << 14,
  kCgHdpLs = 1u << 15,
  kCgHdpMgcg = 1u << 16,
};
// 15.2 power-gating features. kPgUvd / kPgVce are SMU messages (the multimedia power gating of the Dpm companion), not register sequences
// of this class: they are reported for the power management and the video engines.
enum PgFeature : uint32_t {
  kPgSdma = 1u << 0,   // GFX6 DMA engine gating
  kPgGfx = 1u << 1,    // graphics CGPG through the RLC
  kPgUvd = 1u << 2,
  kPgVce = 1u << 3,
};
enum class GatingDriver : uint8_t { Radeon, Amdgpu };
struct GatingFeatures {
  uint32_t clock = 0;   // CgFeature bits
  uint32_t power = 0;   // PgFeature bits
};
// The flags Linux sets at the commit the document names (15.2 tables).
GatingFeatures gating_features(Chip chip, GatingDriver driver);

// The blocks of update() (RADEON_CG_BLOCK_*).
enum GatingBlock : uint32_t {
  kGateGfx = 1u << 0,
  kGateMc = 1u << 1,
  kGateSdma = 1u << 2,
  kGateBif = 1u << 3,
  kGateUvd = 1u << 4,
  kGateHdp = 1u << 5,
  kGateVce = 1u << 6,
};

// 15.1: the MC registers that carry MC_LS_ENABLE (bit 19) and MC_CG_ENABLE (bit 18), in the drivers' order (the same on both generations).
inline constexpr uint32_t kMcGatingRegisters[9] = {0x20B8, 0x20C0, 0x20BC, 0x2478, 0x3350, 0x264C, 0x2648, 0x2650, 0x15C0};
inline constexpr uint32_t kMcLsEnable = 1u << 19;
inline constexpr uint32_t kMcCgEnable = 1u << 18;

// 15.1 constants.
inline constexpr uint32_t kGfx6CgtsDefault = 0x96940200;        // CGTS_SM_CTRL_REG with MGCG on
inline constexpr uint32_t kGfx6SerdesMgcgOn = 0x00D000FF;       // RLC_SERDES_WR_CTRL commands
inline constexpr uint32_t kGfx6SerdesMgcgOff = 0x00E000FF;
inline constexpr uint32_t kGfx6SerdesCgcgOn = 0x00B000FF;
inline constexpr uint32_t kGfx6SerdesCgcgOnAfter = 0x007000FF;
inline constexpr uint32_t kGfx6GcpmGeneral3 = 0x00000080;
inline constexpr uint32_t kDmaClockOn = 0x00000100;             // DMA_CLK_CTRL / SDMA0_CLK_CTRL
inline constexpr uint32_t kDmaClockOff = 0xFF000000;
inline constexpr uint32_t kSdmaLightSleep = 0x100;              // SDMA0_POWER_CNTL
inline constexpr uint32_t kGfx6UvdMemGating = 0x3FFF;           // UVD_CGC_MEM_CTRL
inline constexpr uint32_t kGfx7UvdMemGating = 0xFFF;
// 15.2 Cape Verde power gating.
inline constexpr uint32_t kDmaPgfsmStart = 0x00002000;
inline constexpr uint32_t kDmaPgfsmConfig = 0x100010FF;
inline constexpr uint32_t kDmaPgfsmZeroWrites = 5;
inline constexpr uint32_t kRlcTtopDelay = 0x10;
inline constexpr uint32_t kRlcAutoPgIdleThreshold = 0x700;

// What the sequences saw. The drivers carry on after every one of these time-outs; the unit counts them.
struct GatingReport {
  uint32_t gui_idle_timeouts = 0;    // GFX6: RLC_STAT never read clock and power on (and RLC busy and light sleep off)
  uint32_t serdes_timeouts = 0;      // an RLC halt whose SERDES masters stayed busy
  uint32_t safe_mode_timeouts = 0;   // GFX7: RLC_GPM_STAT or the RLC_GPR_REG2 request bit did not answer
  bool clock_gating_on = false;      // init_clock_gating() ran last (not fini)
  bool power_gating_on = false;
};

class AmdSiGating final : public IAmdSiResetHooks {
 public:
  AmdSiGating(AmdSiRegisterAccess& access, Chip chip, GatingFeatures features);
  AmdSiGating(const AmdSiGating&) = delete;
  AmdSiGating& operator=(const AmdSiGating&) = delete;

  const GatingFeatures& features() const { return features_; }
  // The flags the next sequences use (the bring-up takes them from its options).
  void set_features(GatingFeatures features) { features_ = features; }
  const GatingReport& report() const { return report_; }

  // --- the sequences of 7.7 step 3 and 15.7
  // 15.2 (si_init_pg): with any power-gating flag, the DMA PGFSM set-up, the always-on CU mask from `config`, graphics CGPG set-up (with
  // the two RLC buffer addresses) when kPgGfx, then the DMA and graphics enables. GFX7: the RLC graphics gating flags are clear on every
  // chip in both drivers (15.2), so nothing is written (status file).
  void init_power_gating(const GfxConfig& config, uint64_t save_restore_gpu, uint64_t clear_state_gpu);
  void fini_power_gating();
  // 15.1: GFX6 graphics, MC, DMA, BIF, HDP, then UVD and its dynamic clock mode; GFX7 graphics, the UVD dynamic clock mode, then MC, SDMA,
  // BIF, UVD, HDP. VCE is the video engine's (vce_init_clock_gating() / update(kGateVce)).
  void init_clock_gating();
  // The reverse: GFX6 UVD then the rest; GFX7 the blocks then graphics.
  void fini_clock_gating();
  // IAmdSiResetHooks (15.6 step 1): power then clock gating off.
  void disable_gating() override;

  // `blocks` (GatingBlock bits) on or off, in the drivers' order: graphics (GUI idle off, MGCG then CGCG to gate, the reverse to ungate,
  // GUI idle on), MC (not on GFX7 APUs), DMA / SDMA, BIF, UVD (chips with UVD), HDP, VCE (GFX7 chips with VCE).
  void update(uint32_t blocks, bool enable);

  // --- the pieces (public for the tests and the other blocks)
  // CP_INT_CNTL_RING0 context busy / empty; on GFX6 turning them off then reads DB_DEPTH_INFO and waits (6.6) for RLC_STAT to show the
  // graphics clock and power on with RLC busy and light sleep off.
  void set_gui_idle_interrupt(bool enable);
  // RLC_CNTL cleared (when enabled) and the SERDES masters waited for (GFX7: RLC_GPM_STAT busy first); returns the old RLC_CNTL.
  uint32_t halt_rlc();
  // RLC_CNTL written back when it differs.
  void restore_rlc(uint32_t rlc_cntl);
  // GFX7 (amdgpu): the safe-mode request with its two waits; nothing (true) when the RLC is not running or on GFX6. False on a time-out.
  [[nodiscard]] bool enter_safe_mode();
  void exit_safe_mode();
  void set_mgcg(bool enable);
  void set_cgcg(bool enable);
  void set_mc_ls(bool enable);
  void set_mc_mgcg(bool enable);
  void set_dma_mgcg(bool enable);   // GFX6 DMA, GFX7 SDMA
  void set_sdma_ls(bool enable);    // GFX7 only
  void set_bif_ls(bool enable);
  void set_uvd_mgcg(bool enable);
  // UVD_CGC_CTRL / UVD_CGC_CTRL2 dynamic clock mode (hardware mode, as both drivers use; `software` the other branch).
  void set_uvd_dcm(bool software);
  void set_hdp_mgcg(bool enable);
  void set_hdp_ls(bool enable);
  // VCE 2.0 (GFX7 chips with VCE; nothing elsewhere).
  void vce_init_clock_gating();
  void vce_set_mgcg(bool enable, bool software);
  // GFX6 power gating pieces.
  void init_dma_pg();
  void set_dma_pg(bool enable);
  void init_gfx_cgpg(uint64_t save_restore_gpu, uint64_t clear_state_gpu);
  void set_gfx_cgpg(bool enable);
  void init_always_on_cus(const GfxConfig& config);

 private:
  void serdes_command(uint32_t command);
  bool gfx6() const { return access_.generation() == Generation::Gfx6; }
  bool has(uint32_t feature) const { return (features_.clock & feature) != 0; }

  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
  GatingFeatures features_;
  GatingReport report_;
};

}  // namespace hardware::amd_si
