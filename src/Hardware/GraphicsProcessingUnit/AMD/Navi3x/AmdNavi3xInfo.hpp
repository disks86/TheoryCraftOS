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

// What a GC 11 device tells user space (Navi3x.md 17.1) and the kernel-side settings of 16.5 that decide it:
//
//  - the `amdgpu_user_queue` setting (16.5): -1 or 0 kernel queues only, 1 kernel and user queues, 2 user queues only; and the engines
//    that then accept user queues (`userq_ip_mask`: GFX, COMPUTE and DMA once the MES runs);
//  - the cache geometry of the IP discovery `gc_info` table (v1.2 to v1.5: TCP L1, SQC per WGP and its instruction / data caches, GL1C
//    per SA and per instance, GL2C per GPU; AmdgpuCore.IpBlocks.md), which AmdCore's discovery parser does not keep (R6);
//  - the MALL size from the MALL table (7.6: Strix Halo doubles it);
//  - the GFX11 fields of AmdCore's AmdInfoDeviceState for DEV_INFO, and the answers of IAmdInfoDevice::gfx_shadow / sdma_csa (DEV_INFO
//    and UQ_FW_AREAS: gfx shadow 73728 / 256, CSA 484 / 256, compute EOP 2048 / 256, SDMA CSA 32 / 4).
//
// The workarounds of 16.3 are Mesa's: user space chooses them from the family and the external revision DEV_INFO reports (the export
// conflict on GFX11 but not GFX11.5, DRAW_OPAQUE on GFX11.5, the SMEM / NULL PRT rule except GFX1156, the Navi 33 cache override); the
// kernel's part is to report the identity, the VGPR count and the discovery cache sizes unchanged, which fill_device_state does (L2).
//
// Pure functions of their inputs: nothing here touches the device.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqd.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x {

// --- 16.5 kernel and user queues --------------------------------------------------------------------------------------------------------
enum class QueueMode : uint8_t { kKernelOnly, kKernelAndUser, kUserOnly };
// The `amdgpu_user_queue` setting: -1 and 0 kernel only, 1 both, 2 user only; any other value is refused (absent).
[[nodiscard]] Optional<QueueMode> queue_mode_from_setting(int setting);
inline constexpr bool kernel_queues_enabled(QueueMode mode) { return mode != QueueMode::kUserOnly; }
inline constexpr bool user_queues_enabled(QueueMode mode) { return mode != QueueMode::kKernelOnly; }
// HW_IP_INFO `available_rings` of the gfx, compute and DMA engines: the ready kernel rings user space may submit to through
// DRM_AMDGPU_CS (17.3). In the user-queues-only mode the kernel rings stay the kernel's own (16.5), so none is offered.
inline constexpr uint32_t submission_rings(QueueMode mode, uint32_t ready_kernel_rings) {
  return kernel_queues_enabled(mode) ? ready_kernel_rings : 0u;
}

// AMDGPU_HW_IP_* bits of userq_ip_mask (AmdgpuCore.Uapi.md).
inline constexpr uint32_t kHwIpGfx = 0, kHwIpCompute = 1, kHwIpDma = 2;
// The engines that accept user queues: GFX, COMPUTE and DMA when user queues are on and the MES runs (user queues are MES queues, 17.2);
// 0 otherwise.
uint32_t userq_ip_mask(QueueMode mode, bool mes_running);

// --- 17.1 the queue work areas ------------------------------------------------------------------------------------------------------------
// (Sizes: kGfxShadowBytes / kGfxCsaBytes / kComputeEopBytes / kSdmaCsaBytes and their alignments in AmdNavi3xMqd.hpp.)
// The gfx shadow, CSA and compute EOP sizes (IAmdInfoDevice::gfx_shadow). GC 11 always has them: user gfx queues always carry a shadow
// buffer and a CSA (16.4), so they are reported whether or not kernel queues shadow their registers.
amd_core::AmdInfoGfxShadow gfx_shadow_info();
amd_core::AmdInfoSdmaCsa sdma_csa_info();

// --- 7.6 cache geometry from IP discovery ------------------------------------------------------------------------------------------------
struct GcCacheInfo {
  uint16_t version_major = 0, version_minor = 0;
  uint32_t tcp_l1_size = 0;                 // gc_tcp_l1_size
  uint32_t num_sqc_per_wgp = 0;
  uint32_t sqc_inst_cache_size = 0;         // gc_l1_instruction_cache_size_per_sqc
  uint32_t sqc_data_cache_size = 0;         // gc_l1_data_cache_size_per_sqc
  uint32_t gl1c_per_sa = 0, gl1c_size_per_instance = 0;
  uint32_t gl2c_per_gpu = 0;
};
enum class CacheInfoStatus : uint8_t {
  kOk,
  kAbsent,       // no GC table, or a gc_info version without the cache fields (v1.0, v1.1, v2.x): the sizes stay 0
  kTruncated,    // the binary, its table list or the GC table ends before the fields
  kBadLayout,    // not a discovery binary, a GC table whose id or size does not fit its version
};
const char* cache_info_status_name(CacheInfoStatus status);
// Reads the cache fields of the GC table of a discovery binary (the same bytes amd_core::parse_discovery validated: signature, table
// list of version 1 at 0x0C or of version 2 after its count, table 1 = GC). `out` is reset first.
[[nodiscard]] CacheInfoStatus read_gc_cache_info(ConstByteView binary, GcCacheInfo* out);

// --- 7.6 MALL ----------------------------------------------------------------------------------------------------------------------------
// The MALL size in the table's units: v1 sums, for each of the `umc_count` memory channels, twice the per-channel size where its
// m_s_present bit is set, half where its m_half_use bit is set, else the size; v2 is the per-channel size times `umc_count`. GC 11.5.1
// (Strix Halo, two channels per UMC) doubles the result (7.6). 0 for a MALL table that is not valid, a chip without a MALL (3), or more
// than 32 channels on v1 (the masks are 32 bits).
uint64_t mall_size(const amd_core::MallInfo& mall, uint32_t umc_count, const ChipInfo& chip);

// --- 17.1 DEV_INFO --------------------------------------------------------------------------------------------------------------------------
struct DeviceInfoInputs {
  const ChipInfo* chip = nullptr;
  uint32_t device_id = 0, pci_rev = 0;
  uint32_t silicon_rev = 0;                  // STRAP0's silicon revision (chip_rev); the external revision comes from it (1.1)
  GcLimits limits;                           // from gc_info
  const ActiveUnits* units = nullptr;        // 7.6 (read_active_units / program_constants)
  uint32_t tcc_disabled = 0;                 // ConstantsResult::tcc_disabled
  bool truncate_coord = false;               // ConstantsResult::truncate_coord_mode
  uint32_t wave_size = 0, gprs = 0, gl2c_count = 0;   // gc_info: gc_wave_size, gc_num_gprs, gc_num_gl2c
  GcCacheInfo cache;
  uint64_t mall = 0;                         // mall_size()
  QueueMode queue_mode = QueueMode::kKernelOnly;
  bool mes_running = false;
  bool mcbp = false, tmz = false, sriov_vf = false, passthrough = false;
};
// Fills the GC 11 fields of `out` (identity, family, shader engine / array / backend / CU layout, CU bitmap, hardware contexts, wave size,
// VGPRs (gc_num_gprs, or the chip's physical VGPR count when the table gives none: Mesa's limit of 16.3), TCC count and harvest,
// tile-steering override 0, the caches, the MALL, the user-queue mask and the flags); the rest (clocks, VA layout, VRAM, PCIe, firmware)
// is the device's common state and is left as it is. False, with `out` unchanged, without a chip or units, for a silicon revision that has
// no external revision, for units whose backend count does not match their mask, or for a render-backend mask that does not fit DEV_INFO's 32-bit enabled_rb_pipes_mask (R6: the _hi word).
[[nodiscard]] bool fill_device_state(const DeviceInfoInputs& in, amd_core::AmdInfoDeviceState* out);

}  // namespace hardware::amd_navi3x
