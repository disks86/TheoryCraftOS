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
// Clock and power gating of a GFX8 chip (docs/Hardware/AMD/VolcanicIslandsPolaris.md 15.1 to 15.3): the per-chip default features of
// 15.1, the graphics power gating of 15.2 (the Carrizo / Stoney and the Polaris 11 / Polaris 12 / VegaM forms), the graphics clock
// gating of 15.3 by the direct RLC sequences (Fiji, Carrizo, Stoney) and through the SMC (Tonga, Polaris), and the system clock gating
// through the SMC (Tonga, Polaris; the direct system sequences of 15.4 are AmdPolarisClockGating). The SMC path builds the 15.3 request
// word and sends it as the SMU 7 EnableClockGatingFeature / DisableClockGatingFeature messages with the feature mask of each block (the
// block-to-mask table: status file, open gaps).
//
// Threads: the bring-up or reset thread, while no other code changes the gating; the RLC safe mode and the selections take their locks.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// The clock-gating support flags by their bit numbers in FirmwarePspSmu.md 15.1.
namespace cg {
inline constexpr uint64_t kGfxMgcg = 1ull << 0, kGfxMgls = 1ull << 1, kGfxCgcg = 1ull << 2, kGfxCgls = 1ull << 3, kGfxCgts = 1ull << 4,
                          kGfxCgtsLs = 1ull << 5, kGfxCpLs = 1ull << 6, kGfxRlcLs = 1ull << 7, kMcLs = 1ull << 8, kMcMgcg = 1ull << 9,
                          kSdmaLs = 1ull << 10, kSdmaMgcg = 1ull << 11, kBifLs = 1ull << 12, kUvdMgcg = 1ull << 13, kVceMgcg = 1ull << 14,
                          kHdpLs = 1ull << 15, kHdpMgcg = 1ull << 16, kRomMgcg = 1ull << 17, kDrmLs = 1ull << 18, kBifMgcg = 1ull << 19,
                          kGfx3dCgcg = 1ull << 20, kGfx3dCgls = 1ull << 21;
}  // namespace cg
// The power-gating support flags (FirmwarePspSmu.md 15.1).
namespace pg {
inline constexpr uint32_t kGfxPg = 1u << 0, kGfxSmg = 1u << 1, kGfxDmg = 1u << 2, kUvd = 1u << 3, kVce = 1u << 4, kCp = 1u << 5,
                          kRlcSmuHs = 1u << 7, kGfxQuickMg = 1u << 11, kGfxPipeline = 1u << 12;
}  // namespace pg

struct GatingFeatures {
  uint64_t cg = 0;
  uint32_t pg = 0;
  bool any() const { return cg != 0 || pg != 0; }
};
// 15.1. Carrizo power gating only when `rev_id` is not 0 or the part is Bristol Ridge.
GatingFeatures default_gating_features(Chip chip, uint32_t rev_id, const Variants& variants);

enum class GatingStatus : uint8_t {
  Done,
  SafeModeTimeout,   // RLC safe mode could not be entered or left (6.3)
  SerdesTimeout,     // a SERDES idle wait ran out (the sequence went on)
  SmcFailed,         // an SMC message was not answered with OK (the remaining messages were still sent)
};
const char* gating_status_name(GatingStatus status);

struct GatingContext {
  GatingFeatures features;
  uint32_t shader_engines = 1, sh_per_se = 1;   // for the SERDES idle waits
  bool virtual_function = false;                // SR-IOV guest: no gating at all
  bool cg_through_smu = true;                   // power-play feature 0x200 (FirmwarePspSmu.md 15.1): the SMC path is used
};

// ------------------------------------------------------------------------------------------------------------------- 15.2

enum class PowerGatingForm : uint8_t { None, Apu, Polaris };   // Carrizo / Stoney; Polaris 11 / Polaris 12 / VegaM
PowerGatingForm power_gating_form(Chip chip);
// The sequence runs in RLC safe mode when SMG, the RLC-SMU handshake, CP or DMG is enabled.
bool power_gating_needs_safe_mode(const GatingFeatures& features);
// 15.2 gating (`gate`) or ungating. `active_cus`: the argument of PPSMC_MSG_GFX_CU_PG_ENABLE (Polaris form).
[[nodiscard]] GatingStatus set_gfx_power_gating(AmdPolarisAccess& access, const GatingContext& context, bool gate, uint32_t active_cus);

// ------------------------------------------------------------------------------------------------------------------- 15.3

enum class ClockGatingForm : uint8_t { None, Direct, Smc };   // Fiji, Carrizo, Stoney; Tonga, Polaris 10/11/12
ClockGatingForm clock_gating_form(Chip chip);

// The SMC request word: group << 28 | block << 8 | supported-states | requested-states.
inline constexpr uint32_t kCgGroupGfx = 1, kCgGroupSys = 2;
inline constexpr uint32_t kCgBlockGfxCg = 0x01, kCgBlockGfxMg = 0x02, kCgBlockGfx3d = 0x04, kCgBlockGfxRlc = 0x08, kCgBlockGfxCp = 0x10;
inline constexpr uint32_t kCgBlockSysBif = 0x01, kCgBlockSysMc = 0x02, kCgBlockSysRom = 0x04, kCgBlockSysDrm = 0x08, kCgBlockSysHdp = 0x10,
                          kCgBlockSysSdma = 0x20;
inline constexpr uint32_t kCgSupportCg = 0x10, kCgSupportLs = 0x20, kCgStateCg = 0x01, kCgStateLs = 0x02;
inline constexpr uint32_t cg_request_word(uint32_t group, uint32_t block, uint32_t supported, uint32_t requested) {
  return group << 28 | block << 8 | supported | requested;
}
inline constexpr uint32_t kMaxCgRequests = 8;
// The graphics words of the chip in sending order (Tonga: CG, MG; Polaris: CG, 3D, MG, RLC, CP), blocks without a supported state left
// out. Returns the count (0 on the other chips).
uint32_t gfx_cg_requests(Chip chip, const GatingFeatures& features, bool gate, ArrayView<uint32_t> out);
// The system words (Tonga, Polaris): MC, SDMA, HDP, BIF LS, BIF CG, DRM LS, ROM CG, each only with its feature.
uint32_t system_cg_requests(Chip chip, const GatingFeatures& features, bool gate, ArrayView<uint32_t> out);

// One SMU 7 message a request word turns into: EnableClockGatingFeature (0x260) or DisableClockGatingFeature (0x261) with a mask.
struct SmcCgMessage {
  uint16_t message = 0;
  uint32_t mask = 0;
};
// The clock-gating state first, then the light-sleep state, each only if supported. Returns the count (0 for an unknown block).
uint32_t translate_cg_request(uint32_t word, SmcCgMessage out[2]);
// Every word, translated and sent through the SMC mailbox.
[[nodiscard]] GatingStatus send_cg_requests(AmdPolarisAccess& access, ArrayView<const uint32_t> words);

// 15.3 graphics clock gating: gate = MGCG then CGCG (each enabled by its feature, else its disable sequence); ungate = CGCG then MGCG
// off. Direct form inside RLC safe mode; SMC form by request words.
[[nodiscard]] GatingStatus set_gfx_clock_gating(AmdPolarisAccess& access, const GatingContext& context, bool gate);
// The direct sequences by themselves (Fiji, Carrizo, Stoney), safe mode already entered.
[[nodiscard]] bool direct_mgcg(AmdPolarisAccess& access, const GatingContext& context, bool enable);
[[nodiscard]] bool direct_cgcg(AmdPolarisAccess& access, const GatingContext& context, bool enable);

// System clock gating: Tonga and Polaris through the SMC words; Fiji, Carrizo and Stoney through the direct writes of 15.4 for the
// features they have; nothing on Topaz and VegaM.
[[nodiscard]] GatingStatus set_system_clock_gating(AmdPolarisAccess& access, const GatingContext& context, bool gate);

}  // namespace hardware::amd_polaris
