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

// The fused configuration of a Gen11 GT (docs/Hardware/Intel/Gen11IceLake.md 7.3) and what follows from it: the engine list with the
// SFC rule, the slice/subslice/EU/L3-bank masks, the two pixel pipes, the default MCR steering of 6.2, the R_PWR_CLK_STATE request values
// of 15.4, the L3 configuration and URB size of 11.2, the pixel-pipe hash table of 11.3, thread limits (11.1) and context image sizes.
//
// decode_topology() is pure (fuse values in, topology out); read_topology() reads the five fuse registers through the uncore (they sit in
// the GT forcewake domain, 0x8D00-0x94CF).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_icl {

// The fuse registers of 5.4.
inline constexpr uint32_t kMirrorFuse3 = 0x9118;          // bits 3:0 L3 bank pair disable
inline constexpr uint32_t kEuDisable = 0x9134;            // bits 7:0 EU disable per EU of a subslice
inline constexpr uint32_t kGtSliceEnable = 0x9138;        // bits 7:0 slice enable
inline constexpr uint32_t kGtSubsliceDisable = 0x913C;    // one bit per subslice
inline constexpr uint32_t kGtVeboxVdboxDisable = 0x9140;  // bits 7:0 VDBOX disable, bits 19:16 VEBOX disable

struct IclFuses {
  uint32_t mirror_fuse3 = 0;
  uint32_t eu_disable = 0;
  uint32_t slice_enable = 1;
  uint32_t subslice_disable = 0;
  uint32_t vebox_vdbox_disable = 0;
};

// One engine of the GT as the hardware names it.
struct IclEngineInfo {
  IclEngine engine;
  intel_mem::EngineClass engine_class;
  uint8_t instance;     // instance within its class (VCS2 is video instance 2)
  uint32_t base;        // MMIO base (5.1)
  const char* name;
};
const IclEngineInfo& engine_info(IclEngine engine);

struct IclTopology {
  uint32_t engines = 0;          // IclEngine bits present after fusing
  uint8_t vdbox_mask = 0;        // physical VDBOX instances present (bit n: VCS n)
  uint8_t vebox_mask = 0;        // physical VEBOX instances present
  uint8_t vdbox_sfc_mask = 0;    // VDBOXes with SFC access (even logical index among the present ones)
  uint8_t slice_mask = 0;
  uint8_t subslice_mask = 0;     // of the single slice
  uint8_t eu_mask = 0;           // the EUs enabled in every subslice
  uint8_t l3_bank_pair_mask = 0; // ~MIRROR_FUSE3 & 0xF
  uint8_t subslices = 0;
  uint8_t eus_per_subslice = 0;
  uint8_t l3_banks = 0;          // two per enabled pair
  uint8_t pixel_pipe0_subslices = 0;   // subslices 0-3
  uint8_t pixel_pipe1_subslices = 0;   // subslices 4-7

  uint32_t eu_total() const { return uint32_t{subslices} * eus_per_subslice; }
  uint32_t hardware_threads() const { return eu_total() * kThreadsPerEu; }
  // 11.1: compute threads of one subslice (7 per EU, at most 56).
  uint32_t compute_threads_per_subslice() const { return uint32_t{eus_per_subslice} * kThreadsPerEu; }
  // 11.1: MEDIA_VFE_STATE "maximum number of threads": subslices x 8 EUs x 8 (thread IDs are numbered as if an EU had 8 threads).
  uint32_t vfe_max_threads() const { return uint32_t{subslices} * 64; }
  // 11.1: scratch space is sized for 64 thread IDs per subslice.
  static constexpr uint32_t kScratchIdsPerSubslice = 64;
  bool has(IclEngine engine) const { return (engines & engine_bit(engine)) != 0; }
};

// 7.3 steps 1 to 7. Invalid when the slice fuse is not 1 (every Gen11 part has one slice), no subslice or no EU is enabled, or no L3 bank
// pair is: a part that cannot run anything.
[[nodiscard]] intel_mem::MemStatus decode_topology(IclPlatform platform, const IclFuses& fuses, IclTopology* out);
// Reads the five fuse registers. NoWake when the GT well cannot be woken, Dead when a fuse reads all-ones.
[[nodiscard]] intel_mem::MemStatus read_fuses(intel_mem::IntelMemUncore& uncore, IclFuses* out);
[[nodiscard]] intel_mem::MemStatus read_topology(intel_mem::IntelMemUncore& uncore, IclPlatform platform, IclTopology* out);

// What intel_mem's forcewake needs to leave the wells of fused-off engines alone (6.1), and its steering (6.2).
intel_mem::MediaEngineMask media_engines(const IclTopology& topology);
intel_mem::SteerTopology steer_topology(const IclTopology& topology, const IclFuses& fuses);

// 6.2 rule 1: slice 0 and the lowest enabled subslice. The MCR selector (0xFDC) value made from the current one: bits 30:24 cleared,
// subslice << 24 set; the multicast bit (31) and the low bits are kept.
inline constexpr uint32_t kMcrSelector = 0xFDC;
inline constexpr uint32_t kMcrSliceSubsliceMask = 0x7F000000;
uint32_t default_steering_subslice(const IclTopology& topology);
uint32_t default_steering_value(const IclTopology& topology, uint32_t current_selector);
// 6.2 rule 3: reads of 0xB100-0xB3FF need explicit steering when the default subslice is not also an enabled L3 bank.
bool l3_bank_reads_need_steering(const IclTopology& topology);

// 15.4 R_PWR_CLK_STATE (render context image dword 0x43, register 0x20C8).
inline constexpr uint32_t kRpcsEnable = 1u << 31;
inline constexpr uint32_t kRpcsSliceRequest = 1u << 18;
inline constexpr RegisterField kRpcsSliceCount{12, 6};
inline constexpr uint32_t kRpcsSubsliceRequest = 1u << 11;
inline constexpr RegisterField kRpcsSubsliceCount{8, 3};
inline constexpr RegisterField kRpcsEuMax{4, 4};
inline constexpr RegisterField kRpcsEuMin{0, 4};
struct RpcsRequest {
  uint32_t subslices = 0;     // wanted subslices of the slice (1 .. enabled)
  uint32_t eus = 0;           // 0: no EU gating; else min = max = eus (1 .. EUs per subslice)
};
// The register value for a request. BadArgument for a count outside the fused configuration, or an odd count above min(4, enabled / 2)
// (the hardware sees the 8 subslices as 2 slices of 4 and can only drop to whole slices there). A request for every subslice without EU
// gating is "no request": 0.
[[nodiscard]] intel_mem::MemStatus rpcs_value(const IclTopology& topology, const RpcsRequest& request, uint32_t* value);

// 11.2: the single validated L3 configuration (URB 32 ways, all-clients 64 ways, full ways, error detection behaviour control).
inline constexpr uint32_t kL3cntlreg = 0x7034;
inline constexpr uint32_t kL3UrbWays = 32;
inline constexpr uint32_t kL3AllWays = 64;
inline constexpr uint32_t kL3ConfigValue = (kL3AllWays << 25) | (kL3UrbWays << 1) | (1u << 10) | (1u << 9);
static_assert(kL3ConfigValue == 0x80000640, "11.2");
// One way is 4 KiB per L3 bank; the URB is 32 ways.
uint32_t l3_way_kib(const IclTopology& topology);
uint32_t urb_kib(const IclTopology& topology);
inline constexpr uint32_t kUrbChunkKib = 8;
// 11.2: the first stage's URB start (in 8 KiB chunks) is at least 4 when push constants are used, may be 0 otherwise.
inline constexpr uint32_t kUrbPushConstantChunks = 4;
constexpr uint32_t urb_first_start_chunk(bool push_constants) { return push_constants ? kUrbPushConstantChunks : 0; }

// 11.3 pixel-pipe hashing. Needed only when the two pixel pipes have different subslice counts.
bool needs_pixel_hash(const IclTopology& topology);
// The 16 x 16 table: entry j + 16 i = ((i + j) mod 3 & 1) XOR flip, flip = 1 when pipe 0 has fewer subslices than pipe 1.
void pixel_hash_table(const IclTopology& topology, uint8_t (&table)[256]);
// SLICE_HASH_TABLE (Structures companion): 32 dwords, 16 rows of 64 bits, each row 16 entries of 4 bits, entry j of a row at bits 4j.
inline constexpr uint32_t kSliceHashTableDwords = 32;
inline constexpr uint32_t kSliceHashTableAlign = 64;
void pack_slice_hash_table(const uint8_t (&table)[256], uint32_t (&dwords)[kSliceHashTableDwords]);
// 3DSTATE_SLICE_TABLE_STATE_POINTERS (pointer: the table's offset from dynamic state base, 64-byte aligned) and 3DSTATE_3D_MODE with the
// slice hashing table enable and its mask bit. False for a misaligned offset.
inline constexpr uint32_t kSliceTableStatePointersHeader = 0x79200000;
inline constexpr uint32_t k3dModeHeader = 0x791E0000;
inline constexpr uint32_t k3dModeSliceHashingTableEnable = 1u << 6;
[[nodiscard]] bool emit_slice_table_pointers(uint32_t dynamic_state_offset, uint32_t (&dwords)[2]);
void emit_3d_mode_slice_hashing(uint32_t (&dwords)[2]);

// 7.3: context images, the first page being the per-process status page.
inline constexpr uint32_t kRenderContextPages = 14;
inline constexpr uint32_t kOtherContextPages = 2;
constexpr uint32_t context_pages(IclEngine engine) { return engine == IclEngine::Rcs0 ? kRenderContextPages : kOtherContextPages; }

}  // namespace hardware::intel_icl
