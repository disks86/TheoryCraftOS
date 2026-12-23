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

// The state a wave starts with (docs/Hardware/AMD/GcnShaderIsa.md section 7 and 11.2): which system SGPRs follow (or, for the merged
// stages, precede) the user SGPRs, which system VGPRs are loaded from v0, the packed values those registers carry, and the NGG rules of
// 11.6 and 11.7 (GS_ALLOC_REQ counts with the GFX10 zero-primitive workaround, the PRIM export word, subgroup and workgroup limits, the
// compute thread-count registers).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaProgram.hpp"

namespace hardware::amd_isa {

// ---------------------------------------------------------------- system SGPRs (11.2)

// The shader stage as the launch tables of 11.2 distinguish it.
enum class LaunchStage : uint8_t {
  LegacyVs,     // VS (GFX6 to GFX10.3), running a vertex shader
  TesAsVs,      // VS running a tessellation evaluation shader
  Es,           // ES (GFX6 to GFX8), vertex shader
  TesAsEs,      // ES running a tessellation evaluation shader
  LegacyGs,     // GS (GFX6 to GFX8)
  Ls,           // LS (GFX6 to GFX8)
  Hs,           // HS (GFX6 to GFX8)
  MergedHs,     // LS+HS (GFX9+)
  MergedGs,     // ES+GS, legacy or NGG (GFX9+)
  Ps,
  Cs,
};
const char* launch_stage_name(LaunchStage stage);

enum class SysSgpr : uint8_t {
  DriverLo, DriverHi,          // s0/s1 of the merged stages: the pointer pair from the registers of section 7
  TessOffchipOffset, MergedWaveInfo, TessFactorOffset, ScratchOffset, TcsWaveId, GsVsRingOffset, GsTgInfo, AttrRingOffset, Unused,
  StreamoutConfig, StreamoutWriteIndex, StreamoutOffset0, StreamoutOffset1, StreamoutOffset2, StreamoutOffset3,
  EsGsRingOffset, GsWaveId, PrimMask, PopsCollisionWaveId, ProvokingVertexInfo,
  WorkgroupIdX, WorkgroupIdY, WorkgroupIdZ, ThreadGroupInfo,
};
const char* sys_sgpr_name(SysSgpr sgpr);

// The RSRC2 enables and stage options that decide which system SGPRs come.
struct LaunchOptions {
  uint8_t user_sgprs = 0;
  bool scratch = false;             // SCRATCH_EN: the scratch offset SGPR (GFX6 to GFX10.3)
  bool ngg = false;                 // MergedGs on GFX10/10.3 (GFX11+ is always NGG)
  bool streamout = false;           // SO_EN (LegacyVs, TesAsVs)
  uint8_t streamout_buffers = 0;    // SO_BASE0..3_EN as bits 0-3
  bool pops = false;                // Ps, GFX9 to GFX10.3
  bool provoking_vertex = false;    // Ps: LOAD_PROVOKING_VTX (GFX10.3+)
  bool tgid_x = false, tgid_y = false, tgid_z = false, tg_size = false;   // Cs
};

struct SgprSlot {
  SysSgpr value;
  uint8_t sgpr;
};
struct SgprLayout {
  SgprSlot system[16];
  uint8_t system_count = 0;
  uint8_t user_base = 0;          // the first user SGPR: s0, or s8 on the merged stages
  uint8_t total = 0;              // SGPRs the hardware initialises
  // The SGPR holding `value`, if the layout has it.
  [[nodiscard]] Optional<uint8_t> find(SysSgpr value) const;
};
// NotOnLevel for a stage the level does not have (and for GFX12.5 graphics), NotAllowed for options that do not apply to the stage or
// level, TooMany for more user SGPRs than the stage takes.
[[nodiscard]] ProgramStatus launch_sgprs(const IsaTarget& target, LaunchStage stage, const LaunchOptions& options, SgprLayout* out);

// GFX12 compute: the workgroup IDs and the wave's index in the group are in trap temporaries, not SGPRs (11.2).
struct Gfx12WorkgroupIds {
  uint32_t x = 0, y = 0, z = 0;
  uint8_t wave_in_group = 0;
};
// TTMP9 = X, TTMP7 = Y [15:0] and Z [31:16], TTMP8 [29:25] = wave ID in the group.
constexpr Gfx12WorkgroupIds decode_gfx12_workgroup_ids(uint32_t ttmp7, uint32_t ttmp8, uint32_t ttmp9) {
  return Gfx12WorkgroupIds{ttmp9, ttmp7 & 0xFFFFu, ttmp7 >> 16, static_cast<uint8_t>((ttmp8 >> 25) & 0x1Fu)};
}
inline constexpr uint32_t kGfx12WorkgroupIdXTtmp = 9, kGfx12WorkgroupIdYZTtmp = 7, kGfx12WaveIdTtmp = 8;

// ---------------------------------------------------------------- system VGPRs (11.2)

enum class SysVgpr : uint8_t {
  None,              // not loaded (beyond VGPR_COMP_CNT) or unused
  User,              // a slot the hardware loads with a user-defined value (the "(user)" entries)
  VertexId, InstanceId, PrimitiveId, RelPatchId,
  PatchId, TcsRelIds,                      // HS: patch ID, relative patch ID [7:0] | invocation ID [12:8]
  TessU, TessV,
  VtxOffset0, VtxOffset1, VtxOffset2, VtxOffset3, VtxOffset4, VtxOffset5,   // legacy GS GFX6-8: one per VGPR
  VtxOffsets01, VtxOffsets23, VtxOffsets45,      // GFX9-11: two 16-bit offsets per VGPR
  VtxOffsets012, VtxOffsets345,                  // GFX12: three 8-bit indices per VGPR (v0 also the invocation ID [31:27])
  GsInvocationId, NggPrimExport,                 // NGG passthrough (GFX10/11): v0 holds the PRIM export word
  LocalIdX, LocalIdY, LocalIdZ, LocalIdPacked,
};
const char* sys_vgpr_name(SysVgpr vgpr);

// The hardware stage's VGPRs, and for the merged stages which API stage's inputs they are.
enum class VgprStage : uint8_t {
  Vertex,       // VS / LS / ES / NGG running a vertex shader (by `hw`)
  TessEval,     // VS / ES / NGG running a TES
  Hs,           // HS inputs (GFX6-8 HS; the first two VGPRs of the merged HS)
  Gs,           // GS inputs (legacy GS GFX6-8; the first VGPRs of the merged GS / NGG)
  Cs,
};
struct VgprOptions {
  HwStage hw = HwStage::Vs;         // Vertex: Vs, Ls, Es, Hs (merged LS part) or Gs (merged ES / NGG part)
  bool ngg = false;                 // Vertex on GFX10+: as NGG (GS stage)
  bool ngg_passthrough = false;     // Gs on GFX10/11: v0 is the PRIM export word
  uint8_t comp_cnt = 3;             // VGPR_COMP_CNT / TIDIG_COMP_CNT: the last VGPR the hardware loads
};
struct VgprLayout {
  SysVgpr v[8] = {};
  uint8_t count = 0;                // VGPRs the hardware loads (comp_cnt + 1, limited by the stage's inputs)
  uint8_t base = 0;                 // the first VGPR: 0, or after the HS / GS inputs for the vertex part of a merged stage
};
// The VGPRs of `stage` from `base` (11.2). On GFX9+ merged stages the vertex part follows the HS inputs (v2) or the GS inputs (v5; v3 on
// GFX12, after its three GS VGPRs). Empty for a stage the level does not have.
[[nodiscard]] Optional<VgprLayout> launch_vgprs(const IsaTarget& target, VgprStage stage, const VgprOptions& options);
// The first VGPR of the LS inputs in a merged HS wave: v2, or v0 when the wave's HS thread count is 0 (the hardware bug of 16).
constexpr uint8_t merged_hs_ls_vgpr_base(uint32_t hs_threads) { return hs_threads == 0 ? 0 : 2; }

// Whether compute work-item IDs come packed in v0 (gfx90a, gfx942, gfx950, GFX11 and later), else in v0, v1, v2 (7, 11.2).
[[nodiscard]] bool packed_work_item_ids(const IsaTarget& target);
struct WorkItemId {
  uint16_t x = 0, y = 0, z = 0;
};
// X [9:0], Y [19:10], Z [29:20]; empty for a component above 1023.
[[nodiscard]] Optional<uint32_t> pack_work_item_id(const WorkItemId& id);
constexpr WorkItemId unpack_work_item_id(uint32_t v) {
  return WorkItemId{static_cast<uint16_t>(v & 0x3FFu), static_cast<uint16_t>((v >> 10) & 0x3FFu), static_cast<uint16_t>((v >> 20) & 0x3FFu)};
}

// ---------------------------------------------------------------- packed system values (11.2)

struct MergedWaveInfo {
  uint8_t es_threads = 0;    // ES / LS thread count [7:0]
  uint8_t gs_threads = 0;    // GS / HS thread count [15:8]
  uint8_t gs_wave_id = 0;    // [23:16]
  uint8_t wave_index = 0;    // wave index in the group [27:24]
  uint8_t waves = 0;         // waves in the group [31:28]
};
[[nodiscard]] Optional<uint32_t> pack_merged_wave_info(const MergedWaveInfo& info);   // empty when a field does not fit
constexpr MergedWaveInfo unpack_merged_wave_info(uint32_t v) {
  return MergedWaveInfo{static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>((v >> 24) & 0xFu),
                        static_cast<uint8_t>(v >> 28)};
}

struct GsTgInfo {
  uint16_t ordered_wave_id = 0;   // [11:0]
  uint16_t vertices = 0;          // [20:12]
  uint16_t primitives = 0;        // [30:22]
};
[[nodiscard]] Optional<uint32_t> pack_gs_tg_info(const GsTgInfo& info);
constexpr GsTgInfo unpack_gs_tg_info(uint32_t v) {
  return GsTgInfo{static_cast<uint16_t>(v & 0xFFFu), static_cast<uint16_t>((v >> 12) & 0x1FFu), static_cast<uint16_t>((v >> 22) & 0x1FFu)};
}

// CS thread-group info: waves in the group [5:0]; the wave ID in the group [11:6] on GFX6 to GFX10, [24:20] on GFX10.3 and GFX11 (and
// the GFX11 family); on GFX12+ the wave ID is in TTMP8 and only the wave count is here.
struct ThreadGroupInfo {
  uint8_t waves = 0;
  uint8_t wave_id = 0;
};
[[nodiscard]] Optional<uint32_t> pack_thread_group_info(const IsaTarget& target, const ThreadGroupInfo& info);
ThreadGroupInfo unpack_thread_group_info(const IsaTarget& target, uint32_t value);

// gs_attr_offset (GFX11+): the attribute ring offset in 512-byte units in [14:0]; mesh shaders get the Z workgroup ID in [31:16].
[[nodiscard]] Optional<uint32_t> pack_gs_attr_offset(uint32_t offset_bytes, uint16_t mesh_workgroup_z);
constexpr uint32_t gs_attr_offset_bytes(uint32_t v) { return (v & 0x7FFFu) * 512u; }
constexpr uint32_t tcs_wave_id(uint32_t v) { return v & 7u; }   // GFX11 [2:0]
// prim_mask: the parameter base for M0; bit 31 set when the barycentric optimisation is active.
constexpr bool prim_mask_barycentric_optimisation(uint32_t v) { return (v >> 31) != 0; }

// The POPS collision wave ID (PS, GFX9 to GFX10.3).
struct PopsCollision {
  uint16_t current_wave = 0;      // [9:0]
  uint16_t newest_overlapped = 0; // [25:16]
  uint8_t packer = 0;             // [28] on GFX9, [29:28] on GFX10/10.3
  bool overlapped = false;        // [31]
};
[[nodiscard]] Optional<PopsCollision> decode_pops_collision(const IsaTarget& target, uint32_t value);

// The GS input vertex offsets (11.2): GFX9 to GFX11 two 16-bit offsets per VGPR (even vertex low); GFX12 three 8-bit indices per VGPR
// at [7:0], [16:9], [25:18], v0 also carrying the invocation ID in [31:27]. GFX6 to GFX8 have one offset per VGPR (no packing).
struct GsVertexOffsets {
  uint16_t offset[6] = {};
  uint8_t invocation_id = 0;      // GFX12 (from v0)
  uint8_t edge_flags = 0;         // GFX9-11 non-passthrough NGG: bits 8-10 of the invocation ID VGPR, as bits 0-2
};
// Decodes the three offset VGPRs (GFX9-11: v0, v1, v4; GFX12: v0, v2 with v[2] unused) and the invocation ID VGPR (GFX9-11: v3).
[[nodiscard]] Optional<GsVertexOffsets> decode_gs_vertex_offsets(const IsaTarget& target, const uint32_t (&vgprs)[3], uint32_t invocation_vgpr);
// The VGPR values the hardware passes for those offsets (for building inputs in an emulator and for tests): GFX9-11 fill the three
// offset VGPRs, GFX12 two (vgprs[2] is 0) with the invocation ID in v0. False for an offset that does not fit (16 bits on GFX9-11, 8
// bits on GFX12, invocation ID 5 bits) and for another level.
[[nodiscard]] bool encode_gs_vertex_offsets(const IsaTarget& target, const GsVertexOffsets& offsets, uint32_t (&vgprs)[3]);
// Where vertex i of a triangle strip with adjacency is read for an odd primitive (11.2): GFX6-8 index (i + 4) % 6, GFX9 the offset pair
// (i / 2 + 2) % 3 at the same half; GFX10+ in order. For even primitives always i.
uint32_t strip_adjacency_vertex(const IsaTarget& target, uint32_t vertex, bool odd_primitive);

// ---------------------------------------------------------------- NGG (11.6, 11.7)

// The NGG PRIM export word (one dword on every level): GFX10/11 indices at [8:0], [18:10], [28:20], edge flags at 9, 19, 29; GFX12
// 8-bit indices at [7:0], [16:9], [25:18], edge flags at 8, 17, 26; bit 31 = null (culled) primitive. Empty for an index that does not
// fit or a level without NGG.
struct NggPrimitive {
  uint16_t vertex[3] = {};
  bool edge[3] = {};
  bool null = false;
};
[[nodiscard]] Optional<uint32_t> ngg_prim_export(const IsaTarget& target, const NggPrimitive& primitive);
[[nodiscard]] Optional<NggPrimitive> decode_ngg_prim_export(const IsaTarget& target, uint32_t value);

// The counts the first wave of an NGG group sends with GS_ALLOC_REQ (11.6). Both must be 0 when either is; on GFX10 a group with 0
// primitives can hang, so it allocates 1 vertex and 1 primitive and exports a degenerate triangle (indices 0, 0, 0) with a NaN position
// from lane 0 (`degenerate` set).
struct NggAllocation {
  uint16_t vertices = 0, primitives = 0;
  bool degenerate = false;
  uint32_t m0 = 0;              // the GS_ALLOC_REQ M0 value
};
[[nodiscard]] Optional<NggAllocation> ngg_allocation(const IsaTarget& target, uint32_t vertices, uint32_t primitives);
inline constexpr uint32_t kNggWorkaroundPositionNan = 0x7FC00000u;   // the quiet NaN written to the workaround's position

// The most primitives per NGG subgroup: GFX11 limits PRIM_GRP_SIZE to 252 (performance), GFX12 to 256; GFX10/10.3 take the NGG
// workgroup limit (256). Empty for levels without NGG data (before GFX10, GFX11.7, GFX12.5, GFX13).
[[nodiscard]] Optional<uint32_t> ngg_max_primitives(const IsaTarget& target);

// Workgroup size rules (11.7): compute 1 to 1024 threads, NGG up to 256 (Mesa's clamp); wave32 only from GFX10.
enum class WorkgroupKind : uint8_t { Compute, Ngg };
[[nodiscard]] ProgramStatus check_workgroup(const IsaTarget& target, WorkgroupKind kind, uint32_t x, uint32_t y, uint32_t z, bool wave32);
// Waves one workgroup takes.
uint32_t waves_per_workgroup(uint32_t threads, bool wave32);

// COMPUTE_NUM_THREAD_X/Y/Z: NUM_THREAD_FULL = the workgroup size per dimension (NUM_THREAD_PARTIAL 0).
struct ComputeThreadRegisters {
  RegWrite x, y, z;
};
[[nodiscard]] ProgramStatus build_compute_num_threads(const IsaTarget& target, uint32_t x, uint32_t y, uint32_t z, ComputeThreadRegisters* out,
                                                      ProgramError* error = nullptr);

}  // namespace hardware::amd_isa
