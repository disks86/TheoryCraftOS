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

// The graphics-core constants of Navi1x.md 7.5 and the texture-cache harvest fix-up of 7.7: GB_ADDR_CONFIG decoding, the render-backend
// map, the tile-steering value of the clear state, DB_RING_CONTROL, the per-VMID shader-memory apertures, the global data store clears,
// the debugger trap of the compute VMIDs, the per-array WGP and CU bitmaps after harvest, and the two TCP mask registers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"

namespace hardware::amd_navi1x {

// Two registers 7.5 uses whose offsets Navi1x.KernelRegisters.md does not list (taken from the GC 10.1 register header; see the status
// file's open gaps): GRBM_CNTL (GC segment 0 word 0x0DA0, READ_TIMEOUT [7:0]) and DB_RING_CONTROL (word 0x13BB, COUNTER_CONTROL [1:0]).
inline constexpr uint32_t kGrbmCntl = 4 * (0x1260 + 0x0DA0);
inline constexpr driver::RegisterField kGrbmCntl_ReadTimeout{0, 8};
inline constexpr uint32_t kDbRingControl = 4 * (0x1260 + 0x13BB);
inline constexpr driver::RegisterField kDbRingControl_CounterControl{0, 2};

inline constexpr uint32_t kCyanSkillfishGbAddrConfig = 0x00100044u;

// 7.5 step 2.
struct AddrConfig {
  uint32_t raw = 0;
  uint32_t pipes = 0;
  uint32_t max_compressed_frags = 0;
  uint32_t rb_per_se = 0;
  uint32_t shader_engines = 0;
  uint32_t pipe_interleave_bytes = 0;
};
AddrConfig decode_addr_config(uint32_t gb_addr_config);

// The fixed scan-converter FIFO sizes of 7.5 step 2.
struct ScFifoSizes {
  uint32_t prim_frontend = 0x20;
  uint32_t prim_backend = 0x100;
  uint32_t hiz_tile = 0;
  uint32_t earlyz_tile = 0x4C0;
};
ScFifoSizes sc_fifo_sizes(Chip chip);

// What the discovery table (or the gpu_info file) says about the shader arrays: arrays per SE, compute units per array, scan converters
// per array and packers per scan converter (7.5 step 4).
struct GcLayout {
  uint32_t sa_per_se = 0;
  uint32_t cu_per_sa = 0;
  uint32_t sc_per_sa = 0;
  uint32_t packers_per_sc = 0;
};
// The layout from the chip's GC information (7.5); false for Cyan Skillfish, whose values come only from a discovery table.
[[nodiscard]] bool layout_from_gc_info(const ChipInfo& chip, GcLayout* out);

inline constexpr uint32_t kMaxShaderEngines = 4;
inline constexpr uint32_t kMaxArraysPerSe = 2;

struct GcConfig {
  AddrConfig addr;
  ScFifoSizes fifo;
  uint32_t rb_bitmap = 0;               // active render backends, rb_per_sa bits per array in (SE, SA) order
  uint32_t active_rbs = 0;              // popcount of rb_bitmap
  uint32_t broadcast_active_rbs = 0;    // active backends of the array left selected (broadcast), for the tile steering
  uint32_t tile_steering = 0;           // PA_SC_TILE_STEERING_OVERRIDE
  uint32_t wgp_bitmap[kMaxShaderEngines][kMaxArraysPerSe] = {};   // active WGPs per array after harvest (7.7)
  uint32_t cu_bitmap[kMaxShaderEngines][kMaxArraysPerSe] = {};    // two CUs per active WGP
  uint32_t active_cus = 0;
};

enum class ConfigStatus : uint8_t {
  kOk,
  kBadLayout,      // a layout value of 0, more SEs or arrays than the register map has, or bitmaps wider than their fields
};

// 7.5 step 4: ceil(log2(value)) (0 for 0 and 1).
uint32_t log2_ceil(uint32_t value);
// 7.5 step 4: the tile-steering value from the counts.
uint32_t tile_steering_value(uint32_t shader_engines, uint32_t sa_per_se, uint32_t sc_per_sa, uint32_t rb_per_sa_active, uint32_t packers_per_sc);

// 7.5 steps 1 to 4 and 7.7: reads GB_ADDR_CONFIG (the constant on Cyan Skillfish), the render-backend map and the WGP masks, programs
// GRBM_CNTL.READ_TIMEOUT and computes the tile steering. Restores the broadcast index.
[[nodiscard]] ConfigStatus read_constants(AmdNavi1xGc& gc, const ChipInfo& chip, const GcLayout& layout, GcConfig* out);

// 7.5 steps 5 to 8: DB_RING_CONTROL, SH_MEM_CONFIG/SH_MEM_BASES for VMIDs 0-15, the debugger trap of VMIDs 8-15, the GDS clears.
void program_vmid_apertures(AmdNavi1xGc& gc);
inline constexpr uint32_t kShMemConfig = 0x0000C00Cu;
inline constexpr uint32_t kShMemBasesGraphics = 0x20001000u;
inline constexpr uint32_t kShMemBasesCompute = 0x60006000u;
inline constexpr uint32_t kFirstComputeVmid = 8;

// 7.7 for one array: the two masks from the active-WGP bitmap, and the new register values from the old ones.
struct TcpMasks {
  uint32_t refill = 0;
  uint32_t invalidate = 0;
};
TcpMasks tcp_harvest_masks(uint32_t active_wgps, uint32_t wgps_per_sa);
uint32_t tcp_invreq_value(uint32_t old_value, uint32_t invalidate, uint32_t wgps_per_sa);
uint32_t tcp_targets_value(uint32_t old_value, uint32_t refill, uint32_t wgps_per_sa);
// 7.7 for every SE and SA (Navi 10, 12 and 14; nothing on Cyan Skillfish). kBadLayout when 4W + 5 exceeds 32 bits or the counts exceed
// the register map.
[[nodiscard]] ConfigStatus apply_tcp_harvest(AmdNavi1xGc& gc, const ChipInfo& chip, const GcLayout& layout, uint32_t shader_engines);

}  // namespace hardware::amd_navi1x
