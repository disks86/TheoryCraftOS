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
// The graphics block of a GFX8 chip below the command processor (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.4.2 to 7.4.6, 14.3):
// the constants (address configuration, tile tables, compute-unit discovery, the per-VMID shader memory configuration, GDS, FIFO sizes,
// SPI arbitration), the render backends with the default and harvested raster configuration, the RLC stop / reset / power-gating set-up
// / start with the CP jump-table buffer, the clear-state stream, and the graphics interrupt enables.
//
// Threads: these run in the bring-up thread while nothing else drives the graphics block; the selections they make take the GRBM and
// SRBM mutexes of AmdPolarisAccess, so another user of the selections waits rather than interleaving.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// The largest engine counts a GFX8 chip has (1.4: Tonga and Fiji have 4 SEs of 1 SH; GRBM_GFX_INDEX selects up to 2 SHs per SE).
inline constexpr uint32_t kMaxShaderEngines = 4;
inline constexpr uint32_t kMaxShPerSe = 2;
inline constexpr uint32_t kMaxCuPerSh = 16;          // the width of INACTIVE_CUS
inline constexpr uint32_t kMaxRenderBackends = 16;   // num_rb = min(backends per SE * SEs, 16) (7.4.4)
inline constexpr uint32_t kVmidCount = 16;
inline constexpr uint32_t kFirstComputeVmid = 8;     // 7.4.2 step 8: VMIDs 8..15 belong to the compute scheduler

// Values of the MTYPE and SH_MEM_CONFIG enumerations (7.4.2 names them, the document gives no numbers: status file, open gaps).
inline constexpr uint32_t kMtypeNc = 1, kMtypeCc = 2, kMtypeUc = 3;
inline constexpr uint32_t kShMemAlignmentUnaligned = 3;
inline constexpr uint32_t kShMemAddressHsa64 = 2;
inline constexpr uint64_t kSharedApertureStart = 0x2000000000000000ull;   // 4 GiB long (7.4.2 step 7)
inline constexpr uint32_t kComputeVmidShMemBases = 0x6000 | 0x6000u << 16;

enum class GfxStatus : uint8_t {
  Done,
  BadConfig,       // engine counts outside the limits above (a BIOS table the unit cannot trust), or an inconsistent argument
  SerdesTimeout,   // 7.4.5 step 1: the SERDES masters never went idle
  TooSmall,        // a buffer (clear state, jump tables) does not fit what it must hold
};
const char* gfx_status_name(GfxStatus status);

// The engine counts are inside the limits above and consistent (backends and CUs divide over the SHs).
[[nodiscard]] bool gfx_config_valid(const GfxConfig& config);

// ------------------------------------------------------------------------------------------------------------------- 7.4.3, 7.4.4

// PA_SC_RASTER_CONFIG and PA_SC_RASTER_CONFIG_1 of one SE.
struct RasterPair {
  uint32_t config = 0, config_1 = 0;
};
// The default of 7.4.3 step 2.
RasterPair default_raster_config(Chip chip);

// 7.4.4: the per-SE configurations for a part with disabled backends. `rb_mask`: active backends (rb_per_se bits per SE); `num_rb`:
// min(backends per SE * SEs, 16); `num_se` 1..4; `sh_per_se` at least 1. The result holds num_se entries.
struct HarvestedRaster {
  RasterPair se[kMaxShaderEngines];
};
[[nodiscard]] bool harvested_raster_config(uint32_t rb_mask, uint32_t num_rb, uint32_t num_se, uint32_t sh_per_se, RasterPair defaults,
                                           HarvestedRaster* out);

// What 7.4.3 found and wrote, kept for user space (17) and the clear state (7.4.6).
struct RasterState {
  uint32_t backend_enable_mask = 0;   // (se * sh_per_se + sh) * width bits apart
  uint32_t backends_per_sh = 0;       // the width
  uint32_t num_rb = 0;                // min(backends per SE * SEs, 16)
  bool harvested = false;             // written per SE (7.4.4)
  struct Readback {
    uint32_t cc_rb_backend_disable = 0, gc_user_rb_backend_disable = 0, raster_config = 0, raster_config_1 = 0;
  } readback[kMaxShaderEngines][kMaxShPerSe];
  // SE 0 / SH 0, as appended to the clear state.
  RasterPair first() const { return {readback[0][0].raster_config, readback[0][0].raster_config_1}; }
};
// 7.4.3 steps 1 to 4.
[[nodiscard]] GfxStatus setup_render_backends(AmdPolarisAccess& access, const GfxConfig& config, RasterState* out);

// ------------------------------------------------------------------------------------------------------------------- 7.4.2

struct CuInfo {
  uint32_t bitmap[kMaxShaderEngines][kMaxShPerSe] = {};   // active CUs per SE / SH
  uint32_t active = 0;                                    // the number of active CUs
  uint32_t always_on_mask = 0;                            // bitmap << (se * 16 + sh * 8) for SE 0..1, SH 0..1
  uint32_t always_on = 0;                                 // the number of always-on CUs
};
// 7.4.2 step 5 for one SH: active = ~(cc | user).INACTIVE_CUS masked to `cu_per_sh` bits; always on: the first `always_on_limit`.
uint32_t active_cu_bitmap(uint32_t cc_gc_shader_array_config, uint32_t gc_user_shader_array_config, uint32_t cu_per_sh);
uint32_t always_on_cu_bitmap(uint32_t active_bitmap, uint32_t always_on_limit);

struct GfxConstantsOptions {
  // 7.4.2 step 5: a CU disable mask per SE / SH written to GC_USER_SHADER_ARRAY_CONFIG.INACTIVE_CUS (0: nothing written).
  uint32_t user_cu_disable[kMaxShaderEngines][kMaxShPerSe] = {};
};

struct GfxConstants {
  uint32_t row_size_kib = 0;
  uint32_t gb_addr_config = 0;
  const tables::TileTable* tiles = nullptr;   // kept for user space (17)
  RasterState raster;
  CuInfo cu;
};
// 7.4.2 steps 1 to 10 (step 4 is setup_render_backends()). BadConfig (nothing written) for counts outside the limits.
[[nodiscard]] GfxStatus gfx_constants_init(AmdPolarisAccess& access, const GfxConfig& config, const GfxConstantsOptions& options,
                                           GfxConstants* out);
// Step 7 and 8 values of SH_MEM_CONFIG.
uint32_t sh_mem_config_vmid0();
uint32_t sh_mem_config_vmid();
uint32_t sh_mem_config_compute_vmid();

// ------------------------------------------------------------------------------------------------------------------- 7.4.6

// The words of the clear-state stream (items 1 to 6).
uint32_t clear_state_dwords();
// Items 1 to 6 with `raster` (SE 0 / SH 0) in item 4. False (the writer failed, nothing kept) without room.
[[nodiscard]] bool build_clear_state(AmdPolarisCommandWriter& writer, RasterPair raster);
// The 7.4.7 step 3.11 tail: SET_BASE of the CE partition (base index 3, 0x8000, 0x8000).
inline constexpr uint32_t kCePartitionBaseIndex = 3, kCePartitionBytes = 0x8000;
[[nodiscard]] bool pm4_set_ce_partition(AmdPolarisCommandWriter& writer);

// ------------------------------------------------------------------------------------------------------------------- 7.4.5

inline constexpr uint32_t kRlcResetDelayUs = 50;
inline constexpr uint32_t kRlcStartDelayUs = 50;
inline constexpr uint32_t kRlcSpmVmid = 0xF;
inline constexpr uint32_t kIdlePollCount = 0x60;
inline constexpr uint32_t kPgDelay = 0x10;
inline constexpr uint32_t kSerdesCmdDelay = 3;
inline constexpr uint32_t kGrbmRegSaveGfxIdleThreshold = 0x55F0;

// Which power-gating set-up step 3 does.
enum class RlcPgForm : uint8_t { None, Apu, Polaris };   // Apu: Carrizo, Stoney; Polaris: Polaris 11, Polaris 12, VegaM
RlcPgForm rlc_pg_form(Chip chip);

// The four idle/busy interrupt enables of CP_INT_CNTL_RING0 (CNTX_BUSY, CNTX_EMPTY, CMP_BUSY, GFX_IDLE).
uint32_t idle_busy_interrupt_bits();
void set_idle_busy_interrupts(AmdPolarisAccess& access, bool enable);

struct RlcSetup {
  // Clear-state pointer (RlcPgForm Apu and Polaris): the GPU address of the buffer and its length in dwords.
  uint64_t clear_state_address = 0;
  uint32_t clear_state_dwords = 0;
  // Save/restore lists (8.5) of the RLC image: the parsed header, the processed format and its layout.
  const RlcV2* rlc = nullptr;
  ArrayView<const uint32_t> format;
  const RlcListLayout* layout = nullptr;
  // Apu only: the CP jump-table buffer (256-byte aligned) and the always-on CU mask.
  uint64_t jump_table_address = 0;
  uint32_t always_on_cu_mask = 0;
};
// Step 1. False when the SERDES masters never went idle (RLC stopped and the interrupts off all the same).
[[nodiscard]] bool rlc_stop(AmdPolarisAccess& access, const GfxConfig& config);
// Step 2.
void rlc_reset(AmdPolarisAccess& access);
// Steps 1 to 4. BadConfig (nothing written) when the chip's form needs a clear-state buffer, the lists or (Apu) a jump-table buffer that
// `setup` lacks; SerdesTimeout when step 1 timed out (the RLC is left stopped).
[[nodiscard]] GfxStatus rlc_resume(AmdPolarisAccess& access, const GfxConfig& config, const RlcSetup& setup);
// Software init: RLC_SPM_VMID = 0xF.
void rlc_set_spm_vmid(AmdPolarisAccess& access);

// The CP jump-table buffer of Carrizo and Stoney: the jump tables of CE, PFP, ME, MEC (and MEC2 on Carrizo) one after the other from
// byte 0. `tables` holds exactly cp_jump_table_count(chip) entries, each a whole number of dwords. TooSmall when they do not fit
// `buffer`, BadConfig for another count (nothing written).
[[nodiscard]] GfxStatus fill_cp_jump_table(Chip chip, ArrayView<const ConstByteView> tables, ByteView buffer);

// ------------------------------------------------------------------------------------------------------------------- 14.3

enum class GfxInterrupt : uint8_t {
  GraphicsEndOfPipe,        // CP_INT_CNTL_RING0.TIME_STAMP_INT_ENABLE
  PrivilegedRegister,       // CP_INT_CNTL_RING0.PRIV_REG_INT_ENABLE
  PrivilegedInstruction,    // CP_INT_CNTL_RING0.PRIV_INSTR_INT_ENABLE
  EccError,                 // CP_ECC_ERROR_INT_ENABLE in CP_INT_CNTL, CP_INT_CNTL_RING0..2, CPC_INT_CNTL and the eight pipe registers
  Sq,                       // SQ_INTERRUPT_MSG_CTRL.STALL = 0 enables, 1 disables
  IdleBusy,                 // the four idle/busy enables
};
void set_gfx_interrupt(AmdPolarisAccess& access, GfxInterrupt interrupt, bool enable);
// The end-of-pipe enable of a compute pipe: CP_ME1_PIPEn_INT_CNTL (me 1) or CP_ME2_PIPEn_INT_CNTL (me 2). False (nothing written) for
// another ME or a pipe above 3.
[[nodiscard]] bool set_compute_eop_interrupt(AmdPolarisAccess& access, uint32_t me, uint32_t pipe, bool enable);
// CP_MEn_PIPEm_INT_CNTL; 0 for an ME or pipe that does not exist.
uint32_t compute_pipe_int_cntl(uint32_t me, uint32_t pipe);

}  // namespace hardware::amd_polaris
