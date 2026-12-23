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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaLaunchState.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaScratch.hpp"

namespace hardware::amd_isa {

namespace {

bool gfx6_to_8(const IsaTarget& t) { return below(t, GfxLevel::Gfx9); }
bool gfx12_5(const IsaTarget& t) { return t.level == GfxLevel::Gfx12_5; }

struct SgprList {
  SgprLayout* out;
  uint8_t next;
  void add(SysSgpr v) {
    out->system[out->system_count++] = SgprSlot{v, next++};
  }
};

HwStage hw_stage_of(LaunchStage s) {
  switch (s) {
    case LaunchStage::LegacyVs:
    case LaunchStage::TesAsVs: return HwStage::Vs;
    case LaunchStage::Es:
    case LaunchStage::TesAsEs: return HwStage::Es;
    case LaunchStage::LegacyGs:
    case LaunchStage::MergedGs: return HwStage::Gs;
    case LaunchStage::Ls: return HwStage::Ls;
    case LaunchStage::Hs:
    case LaunchStage::MergedHs: return HwStage::Hs;
    case LaunchStage::Ps: return HwStage::Ps;
    case LaunchStage::Cs: return HwStage::Cs;
  }
  return HwStage::Ps;
}

bool launch_stage_exists(const IsaTarget& t, LaunchStage s) {
  if (gfx12_5(t)) return s == LaunchStage::Cs;   // compute only (5.9.1)
  switch (s) {
    case LaunchStage::LegacyVs:
    case LaunchStage::TesAsVs: return below(t, GfxLevel::Gfx11);
    case LaunchStage::Es:
    case LaunchStage::TesAsEs:
    case LaunchStage::LegacyGs:
    case LaunchStage::Ls:
    case LaunchStage::Hs: return gfx6_to_8(t);
    case LaunchStage::MergedHs:
    case LaunchStage::MergedGs: return !gfx6_to_8(t);
    case LaunchStage::Ps:
    case LaunchStage::Cs: return true;
  }
  return false;
}

// The streamout SGPRs of a legacy VS (11.2): config and write index, then one offset per enabled buffer.
void add_streamout(SgprList& l, const LaunchOptions& o) {
  l.add(SysSgpr::StreamoutConfig);
  l.add(SysSgpr::StreamoutWriteIndex);
  constexpr SysSgpr kOffsets[4] = {SysSgpr::StreamoutOffset0, SysSgpr::StreamoutOffset1, SysSgpr::StreamoutOffset2, SysSgpr::StreamoutOffset3};
  for (uint32_t i = 0; i < 4; ++i)
    if (((o.streamout_buffers >> i) & 1u) != 0) l.add(kOffsets[i]);
}

// The vertex VGPR rows of 11.2, as four slots from v0.
using VertexRow = SysVgpr[4];
constexpr VertexRow kVs6to9 = {SysVgpr::VertexId, SysVgpr::InstanceId, SysVgpr::PrimitiveId, SysVgpr::None};
constexpr VertexRow kVs10 = {SysVgpr::VertexId, SysVgpr::User, SysVgpr::PrimitiveId, SysVgpr::InstanceId};
constexpr VertexRow kVsNgg10to11 = {SysVgpr::VertexId, SysVgpr::User, SysVgpr::User, SysVgpr::InstanceId};
constexpr VertexRow kLs6to9 = {SysVgpr::VertexId, SysVgpr::RelPatchId, SysVgpr::InstanceId, SysVgpr::None};
constexpr VertexRow kLs10 = {SysVgpr::VertexId, SysVgpr::RelPatchId, SysVgpr::User, SysVgpr::InstanceId};
constexpr VertexRow kLs11 = {SysVgpr::VertexId, SysVgpr::User, SysVgpr::User, SysVgpr::InstanceId};
constexpr VertexRow kVertexInstance = {SysVgpr::VertexId, SysVgpr::InstanceId, SysVgpr::None, SysVgpr::None};   // GFX12 VS/LS, ES, GFX9 ES part
constexpr VertexRow kTes = {SysVgpr::TessU, SysVgpr::TessV, SysVgpr::RelPatchId, SysVgpr::PatchId};

uint8_t row_length(const VertexRow& row) {
  uint8_t n = 0;
  for (const SysVgpr v : row) n = static_cast<uint8_t>(v == SysVgpr::None ? n : n + 1);
  return n;
}

// The first VGPR of the vertex part of a merged GS / NGG wave: after the five GS inputs (GFX9-11) or the three of GFX12.
uint8_t merged_gs_es_base(const IsaTarget& t) { return at_least(t, GfxLevel::Gfx12) ? 3 : 5; }

bool fill_row(const VertexRow& row, uint8_t comp_cnt, uint8_t base, VgprLayout* out) {
  const uint8_t length = row_length(row);
  if (comp_cnt >= length) [[unlikely]] return false;   // VGPR_COMP_CNT beyond the stage's inputs
  out->base = base;
  out->count = static_cast<uint8_t>(comp_cnt + 1);
  for (uint32_t i = 0; i < out->count; ++i) out->v[i] = row[i];
  return true;
}

}  // namespace

const char* launch_stage_name(LaunchStage s) {
  switch (s) {
    case LaunchStage::LegacyVs: return "VS";
    case LaunchStage::TesAsVs: return "TES as VS";
    case LaunchStage::Es: return "ES";
    case LaunchStage::TesAsEs: return "TES as ES";
    case LaunchStage::LegacyGs: return "GS";
    case LaunchStage::Ls: return "LS";
    case LaunchStage::Hs: return "HS";
    case LaunchStage::MergedHs: return "LS+HS";
    case LaunchStage::MergedGs: return "ES+GS";
    case LaunchStage::Ps: return "PS";
    case LaunchStage::Cs: return "CS";
  }
  return "?";
}

const char* sys_sgpr_name(SysSgpr s) {
  switch (s) {
    case SysSgpr::DriverLo: return "driver_lo";
    case SysSgpr::DriverHi: return "driver_hi";
    case SysSgpr::TessOffchipOffset: return "tess_offchip_offset";
    case SysSgpr::MergedWaveInfo: return "merged_wave_info";
    case SysSgpr::TessFactorOffset: return "tess_factor_offset";
    case SysSgpr::ScratchOffset: return "scratch_offset";
    case SysSgpr::TcsWaveId: return "tcs_wave_id";
    case SysSgpr::GsVsRingOffset: return "gsvs_ring_offset";
    case SysSgpr::GsTgInfo: return "gs_tg_info";
    case SysSgpr::AttrRingOffset: return "gs_attr_offset";
    case SysSgpr::Unused: return "unused";
    case SysSgpr::StreamoutConfig: return "streamout_config";
    case SysSgpr::StreamoutWriteIndex: return "streamout_write_index";
    case SysSgpr::StreamoutOffset0: return "streamout_offset0";
    case SysSgpr::StreamoutOffset1: return "streamout_offset1";
    case SysSgpr::StreamoutOffset2: return "streamout_offset2";
    case SysSgpr::StreamoutOffset3: return "streamout_offset3";
    case SysSgpr::EsGsRingOffset: return "esgs_ring_offset";
    case SysSgpr::GsWaveId: return "gs_wave_id";
    case SysSgpr::PrimMask: return "prim_mask";
    case SysSgpr::PopsCollisionWaveId: return "pops_collision_wave_id";
    case SysSgpr::ProvokingVertexInfo: return "provoking_vertex_info";
    case SysSgpr::WorkgroupIdX: return "workgroup_id_x";
    case SysSgpr::WorkgroupIdY: return "workgroup_id_y";
    case SysSgpr::WorkgroupIdZ: return "workgroup_id_z";
    case SysSgpr::ThreadGroupInfo: return "thread_group_info";
  }
  return "?";
}

Optional<uint8_t> SgprLayout::find(SysSgpr value) const {
  for (uint32_t i = 0; i < system_count; ++i)
    if (system[i].value == value) return system[i].sgpr;
  return {};
}

ProgramStatus launch_sgprs(const IsaTarget& t, LaunchStage stage, const LaunchOptions& o, SgprLayout* out) {
  if (!launch_stage_exists(t, stage)) [[unlikely]] return ProgramStatus::NotOnLevel;
  if (o.user_sgprs > max_user_sgprs(t, hw_stage_of(stage))) [[unlikely]] return ProgramStatus::TooMany;
  if (o.streamout_buffers > 0xF || (o.streamout_buffers != 0 && !o.streamout)) [[unlikely]] return ProgramStatus::NotAllowed;
  const bool vs_like = stage == LaunchStage::LegacyVs || stage == LaunchStage::TesAsVs;
  if (o.streamout && !vs_like) [[unlikely]] return ProgramStatus::NotAllowed;
  if (o.ngg && (stage != LaunchStage::MergedGs || below(t, GfxLevel::Gfx10))) [[unlikely]] return ProgramStatus::NotAllowed;
  const bool pops_level = at_least(t, GfxLevel::Gfx9) && below(t, GfxLevel::Gfx11);
  if (o.pops && (stage != LaunchStage::Ps || !pops_level)) [[unlikely]] return ProgramStatus::NotAllowed;
  if (o.provoking_vertex && (stage != LaunchStage::Ps || below(t, GfxLevel::Gfx10_3))) [[unlikely]] return ProgramStatus::NotAllowed;
  if ((o.tgid_x || o.tgid_y || o.tgid_z || o.tg_size) && stage != LaunchStage::Cs) [[unlikely]] return ProgramStatus::NotAllowed;

  SgprLayout layout;
  SgprList l{&layout, 0};
  const bool scratch_sgpr = o.scratch && has_scratch_offset_sgpr(t);
  const bool gfx11 = at_least(t, GfxLevel::Gfx11);
  if (stage == LaunchStage::MergedHs || stage == LaunchStage::MergedGs) {
    // s0-s7 come first, the user SGPRs from s8 (11.2).
    l.add(SysSgpr::DriverLo);
    l.add(SysSgpr::DriverHi);
    if (stage == LaunchStage::MergedHs) {
      l.add(SysSgpr::TessOffchipOffset);
      l.add(SysSgpr::MergedWaveInfo);
      l.add(SysSgpr::TessFactorOffset);
      l.add(gfx11 ? SysSgpr::TcsWaveId : SysSgpr::ScratchOffset);
    } else {
      l.add(gfx11 || o.ngg ? SysSgpr::GsTgInfo : SysSgpr::GsVsRingOffset);
      l.add(SysSgpr::MergedWaveInfo);
      l.add(SysSgpr::TessOffchipOffset);
      l.add(gfx11 ? SysSgpr::AttrRingOffset : SysSgpr::ScratchOffset);
    }
    l.add(SysSgpr::Unused);
    l.add(SysSgpr::Unused);
    layout.user_base = 8;
    layout.total = static_cast<uint8_t>(8 + o.user_sgprs);
    *out = layout;
    return ProgramStatus::Ok;
  }

  l.next = o.user_sgprs;
  switch (stage) {
    case LaunchStage::LegacyVs:
      if (o.streamout) add_streamout(l, o);
      break;
    case LaunchStage::TesAsVs:
      if (o.streamout) {
        add_streamout(l, o);
      } else {
        l.add(SysSgpr::Unused);
      }
      l.add(SysSgpr::TessOffchipOffset);
      break;
    case LaunchStage::Es: l.add(SysSgpr::EsGsRingOffset); break;
    case LaunchStage::TesAsEs:
      l.add(SysSgpr::TessOffchipOffset);
      l.add(SysSgpr::Unused);
      l.add(SysSgpr::EsGsRingOffset);
      break;
    case LaunchStage::LegacyGs:
      l.add(SysSgpr::GsVsRingOffset);
      l.add(SysSgpr::GsWaveId);
      break;
    case LaunchStage::Ls: break;
    case LaunchStage::Hs:
      l.add(SysSgpr::TessOffchipOffset);
      l.add(SysSgpr::TessFactorOffset);
      break;
    case LaunchStage::Ps:
      l.add(SysSgpr::PrimMask);
      if (o.pops) l.add(SysSgpr::PopsCollisionWaveId);
      if (o.provoking_vertex) l.add(SysSgpr::ProvokingVertexInfo);
      break;
    case LaunchStage::Cs:
      // GFX12 and later pass the workgroup IDs in TTMP7/TTMP9 instead (11.2).
      if (below(t, GfxLevel::Gfx12)) {
        if (o.tgid_x) l.add(SysSgpr::WorkgroupIdX);
        if (o.tgid_y) l.add(SysSgpr::WorkgroupIdY);
        if (o.tgid_z) l.add(SysSgpr::WorkgroupIdZ);
      }
      if (o.tg_size) l.add(SysSgpr::ThreadGroupInfo);
      break;
    case LaunchStage::MergedHs:
    case LaunchStage::MergedGs: break;
  }
  if (scratch_sgpr) l.add(SysSgpr::ScratchOffset);
  layout.user_base = 0;
  layout.total = l.next;
  *out = layout;
  return ProgramStatus::Ok;
}

const char* sys_vgpr_name(SysVgpr v) {
  switch (v) {
    case SysVgpr::None: return "none";
    case SysVgpr::User: return "user";
    case SysVgpr::VertexId: return "vertex_id";
    case SysVgpr::InstanceId: return "instance_id";
    case SysVgpr::PrimitiveId: return "primitive_id";
    case SysVgpr::RelPatchId: return "rel_patch_id";
    case SysVgpr::PatchId: return "patch_id";
    case SysVgpr::TcsRelIds: return "tcs_rel_ids";
    case SysVgpr::TessU: return "tess_u";
    case SysVgpr::TessV: return "tess_v";
    case SysVgpr::VtxOffset0: return "vtx_offset0";
    case SysVgpr::VtxOffset1: return "vtx_offset1";
    case SysVgpr::VtxOffset2: return "vtx_offset2";
    case SysVgpr::VtxOffset3: return "vtx_offset3";
    case SysVgpr::VtxOffset4: return "vtx_offset4";
    case SysVgpr::VtxOffset5: return "vtx_offset5";
    case SysVgpr::VtxOffsets01: return "vtx_offsets01";
    case SysVgpr::VtxOffsets23: return "vtx_offsets23";
    case SysVgpr::VtxOffsets45: return "vtx_offsets45";
    case SysVgpr::VtxOffsets012: return "vtx_offsets012";
    case SysVgpr::VtxOffsets345: return "vtx_offsets345";
    case SysVgpr::GsInvocationId: return "gs_invocation_id";
    case SysVgpr::NggPrimExport: return "ngg_prim_export";
    case SysVgpr::LocalIdX: return "local_id_x";
    case SysVgpr::LocalIdY: return "local_id_y";
    case SysVgpr::LocalIdZ: return "local_id_z";
    case SysVgpr::LocalIdPacked: return "local_id_packed";
  }
  return "?";
}

Optional<VgprLayout> launch_vgprs(const IsaTarget& t, VgprStage stage, const VgprOptions& o) {
  if (gfx12_5(t) && stage != VgprStage::Cs) [[unlikely]] return {};
  VgprLayout layout;
  const bool merged = !gfx6_to_8(t);
  switch (stage) {
    case VgprStage::Cs: {
      if (o.comp_cnt > 2) [[unlikely]] return {};
      if (packed_work_item_ids(t)) {
        layout.v[0] = SysVgpr::LocalIdPacked;
        layout.count = 1;
      } else {
        constexpr SysVgpr kIds[3] = {SysVgpr::LocalIdX, SysVgpr::LocalIdY, SysVgpr::LocalIdZ};
        layout.count = static_cast<uint8_t>(o.comp_cnt + 1);
        for (uint32_t i = 0; i < layout.count; ++i) layout.v[i] = kIds[i];
      }
      return layout;
    }
    case VgprStage::Hs:
      if (o.hw != HwStage::Hs) [[unlikely]] return {};
      layout.v[0] = SysVgpr::PatchId;
      layout.v[1] = SysVgpr::TcsRelIds;
      layout.count = 2;
      return layout;
    case VgprStage::Gs: {
      if (o.hw != HwStage::Gs) [[unlikely]] return {};
      if (gfx6_to_8(t)) {
        constexpr SysVgpr kLegacy[8] = {SysVgpr::VtxOffset0, SysVgpr::VtxOffset1, SysVgpr::PrimitiveId, SysVgpr::VtxOffset2,
                                        SysVgpr::VtxOffset3, SysVgpr::VtxOffset4, SysVgpr::VtxOffset5, SysVgpr::GsInvocationId};
        for (uint32_t i = 0; i < 8; ++i) layout.v[i] = kLegacy[i];
        layout.count = 8;
        return layout;
      }
      // NGG passthrough exists on GFX10, GFX10.3 and the GFX11 family (11.2).
      if (o.ngg_passthrough && (below(t, GfxLevel::Gfx10) || at_least(t, GfxLevel::Gfx12))) [[unlikely]] return {};
      if (at_least(t, GfxLevel::Gfx12)) {
        if (o.comp_cnt > 2) [[unlikely]] return {};
        constexpr SysVgpr kGfx12[3] = {SysVgpr::VtxOffsets012, SysVgpr::PrimitiveId, SysVgpr::VtxOffsets345};
        layout.count = 3;
        for (uint32_t i = 0; i <= o.comp_cnt; ++i) layout.v[i] = kGfx12[i];
        return layout;
      }
      if (o.comp_cnt > 3) [[unlikely]] return {};
      constexpr SysVgpr kGfx9[4] = {SysVgpr::VtxOffsets01, SysVgpr::VtxOffsets23, SysVgpr::PrimitiveId, SysVgpr::GsInvocationId};
      for (uint32_t i = 0; i <= o.comp_cnt; ++i) layout.v[i] = kGfx9[i];
      if (o.ngg_passthrough) layout.v[0] = SysVgpr::NggPrimExport;
      layout.v[4] = SysVgpr::VtxOffsets45;   // the fifth GS input keeps its slot: the vertex part starts at v5
      layout.count = 5;
      return layout;
    }
    case VgprStage::Vertex:
    case VgprStage::TessEval: break;
  }

  // The vertex part. Which hardware stage runs it decides the row and where it starts.
  const bool as_merged_gs = merged && (o.hw == HwStage::Gs || (o.hw == HwStage::Vs && o.ngg));
  const bool as_merged_hs = merged && o.hw == HwStage::Hs;
  if (o.ngg && below(t, GfxLevel::Gfx10)) [[unlikely]] return {};
  uint8_t base = 0;
  if (as_merged_gs) base = merged_gs_es_base(t);
  if (as_merged_hs) base = 2;
  if (!merged && (o.hw == HwStage::Gs || o.hw == HwStage::Hs)) [[unlikely]] return {};
  if (merged && (o.hw == HwStage::Es || o.hw == HwStage::Ls)) [[unlikely]] return {};
  if (o.hw == HwStage::Vs && !o.ngg && at_least(t, GfxLevel::Gfx11)) [[unlikely]] return {};
  if (o.hw == HwStage::Ps || o.hw == HwStage::Cs) [[unlikely]] return {};

  if (stage == VgprStage::TessEval) {
    if (as_merged_hs || o.hw == HwStage::Ls) [[unlikely]] return {};   // a TES never runs in the LS slot
    if (!fill_row(kTes, o.comp_cnt, base, &layout)) [[unlikely]] return {};
    return layout;
  }
  const VertexRow* row = nullptr;
  if (as_merged_gs) {
    row = (t.level == GfxLevel::Gfx9 || at_least(t, GfxLevel::Gfx12)) ? &kVertexInstance : &kVsNgg10to11;
  } else if (as_merged_hs || o.hw == HwStage::Ls) {
    if (below(t, GfxLevel::Gfx10)) row = &kLs6to9;
    else if (below(t, GfxLevel::Gfx11)) row = &kLs10;
    else if (below(t, GfxLevel::Gfx12)) row = &kLs11;
    else row = &kVertexInstance;
  } else if (o.hw == HwStage::Es) {
    row = &kVertexInstance;
  } else {   // legacy VS
    row = below(t, GfxLevel::Gfx10) ? &kVs6to9 : &kVs10;
  }
  if (!fill_row(*row, o.comp_cnt, base, &layout)) [[unlikely]] return {};
  return layout;
}

bool packed_work_item_ids(const IsaTarget& t) {
  if (t.cdna == Cdna::Gfx90a || t.cdna == Cdna::Gfx942 || t.cdna == Cdna::Gfx950) return true;
  return at_least(t, GfxLevel::Gfx11);
}

Optional<uint32_t> pack_work_item_id(const WorkItemId& id) {
  if (id.x > 0x3FF || id.y > 0x3FF || id.z > 0x3FF) [[unlikely]] return {};
  return uint32_t{id.x} | uint32_t{id.y} << 10 | uint32_t{id.z} << 20;
}

Optional<uint32_t> pack_merged_wave_info(const MergedWaveInfo& i) {
  if (i.wave_index > 0xF || i.waves > 0xF) [[unlikely]] return {};
  return uint32_t{i.es_threads} | uint32_t{i.gs_threads} << 8 | uint32_t{i.gs_wave_id} << 16 | uint32_t{i.wave_index} << 24 |
         uint32_t{i.waves} << 28;
}

Optional<uint32_t> pack_gs_tg_info(const GsTgInfo& i) {
  if (i.ordered_wave_id > 0xFFF || i.vertices > 0x1FF || i.primitives > 0x1FF) [[unlikely]] return {};
  return uint32_t{i.ordered_wave_id} | uint32_t{i.vertices} << 12 | uint32_t{i.primitives} << 22;
}

namespace {
// Where the CS thread-group info keeps the wave ID: [11:6] (6 bits) on GFX6 to GFX10, [24:20] (5 bits) on GFX10.3 and the GFX11 family,
// nowhere from GFX12 (TTMP8).
struct WaveIdField {
  uint8_t shift, width;
};
WaveIdField thread_group_wave_id(const IsaTarget& t) {
  if (below(t, GfxLevel::Gfx10_3)) return WaveIdField{6, 6};
  if (below(t, GfxLevel::Gfx12)) return WaveIdField{20, 5};
  return WaveIdField{0, 0};
}
}  // namespace

Optional<uint32_t> pack_thread_group_info(const IsaTarget& t, const ThreadGroupInfo& i) {
  const WaveIdField f = thread_group_wave_id(t);
  if (i.waves > 0x3F) [[unlikely]] return {};
  if (i.wave_id >= (1u << f.width)) [[unlikely]] return {};
  return uint32_t{i.waves} | uint32_t{i.wave_id} << f.shift;
}

ThreadGroupInfo unpack_thread_group_info(const IsaTarget& t, uint32_t v) {
  const WaveIdField f = thread_group_wave_id(t);
  const uint32_t mask = (1u << f.width) - 1u;
  return ThreadGroupInfo{static_cast<uint8_t>(v & 0x3Fu), static_cast<uint8_t>((v >> f.shift) & mask)};
}

Optional<uint32_t> pack_gs_attr_offset(uint32_t bytes, uint16_t mesh_z) {
  if (bytes % 512 != 0 || bytes / 512 > 0x7FFF) [[unlikely]] return {};
  return bytes / 512 | uint32_t{mesh_z} << 16;
}

Optional<PopsCollision> decode_pops_collision(const IsaTarget& t, uint32_t v) {
  if (below(t, GfxLevel::Gfx9) || at_least(t, GfxLevel::Gfx11)) [[unlikely]] return {};
  const uint32_t packer_mask = t.level == GfxLevel::Gfx9 ? 1u : 3u;
  return PopsCollision{static_cast<uint16_t>(v & 0x3FFu), static_cast<uint16_t>((v >> 16) & 0x3FFu),
                       static_cast<uint8_t>((v >> 28) & packer_mask), (v >> 31) != 0};
}

Optional<GsVertexOffsets> decode_gs_vertex_offsets(const IsaTarget& t, const uint32_t (&vgprs)[3], uint32_t invocation_vgpr) {
  if (gfx6_to_8(t) || gfx12_5(t)) [[unlikely]] return {};
  GsVertexOffsets o;
  if (at_least(t, GfxLevel::Gfx12)) {
    for (uint32_t i = 0; i < 3; ++i) {
      o.offset[i] = static_cast<uint16_t>((vgprs[0] >> (9 * i)) & 0xFFu);
      o.offset[3 + i] = static_cast<uint16_t>((vgprs[1] >> (9 * i)) & 0xFFu);
    }
    o.invocation_id = static_cast<uint8_t>(vgprs[0] >> 27);
    return o;
  }
  for (uint32_t i = 0; i < 3; ++i) {
    o.offset[2 * i] = static_cast<uint16_t>(vgprs[i]);
    o.offset[2 * i + 1] = static_cast<uint16_t>(vgprs[i] >> 16);
  }
  o.invocation_id = static_cast<uint8_t>(invocation_vgpr & 0xFFu);
  o.edge_flags = static_cast<uint8_t>((invocation_vgpr >> 8) & 7u);
  return o;
}

bool encode_gs_vertex_offsets(const IsaTarget& t, const GsVertexOffsets& o, uint32_t (&vgprs)[3]) {
  if (gfx6_to_8(t) || gfx12_5(t)) [[unlikely]] return false;
  if (at_least(t, GfxLevel::Gfx12)) {
    uint32_t v0 = 0, v1 = 0;
    for (uint32_t i = 0; i < 3; ++i) {
      if (o.offset[i] > 0xFF || o.offset[3 + i] > 0xFF) [[unlikely]] return false;
      v0 |= uint32_t{o.offset[i]} << (9 * i);
      v1 |= uint32_t{o.offset[3 + i]} << (9 * i);
    }
    if (o.invocation_id > 0x1F) [[unlikely]] return false;
    vgprs[0] = v0 | uint32_t{o.invocation_id} << 27;
    vgprs[1] = v1;
    vgprs[2] = 0;
    return true;
  }
  for (uint32_t i = 0; i < 3; ++i) vgprs[i] = uint32_t{o.offset[2 * i]} | uint32_t{o.offset[2 * i + 1]} << 16;
  return true;
}

uint32_t strip_adjacency_vertex(const IsaTarget& t, uint32_t vertex, bool odd) {
  if (!odd || at_least(t, GfxLevel::Gfx10) || vertex >= 6) return vertex;
  // GFX6-8 read index (i + 4) % 6; GFX9 the offset pair (i / 2 + 2) % 3 at the same half. Both name the same vertex.
  return (vertex + 4) % 6;
}

Optional<uint32_t> ngg_prim_export(const IsaTarget& t, const NggPrimitive& p) {
  if (below(t, GfxLevel::Gfx10) || gfx12_5(t) || t.level == GfxLevel::Gfx13) [[unlikely]] return {};
  const bool gfx12 = t.level == GfxLevel::Gfx12;
  const uint32_t stride = gfx12 ? 9u : 10u;
  const uint32_t index_bits = gfx12 ? 8u : 9u;
  uint32_t v = p.null ? 1u << 31 : 0u;
  for (uint32_t i = 0; i < 3; ++i) {
    if (p.vertex[i] >= (1u << index_bits)) [[unlikely]] return {};
    v |= uint32_t{p.vertex[i]} << (stride * i);
    v |= uint32_t{p.edge[i]} << (stride * i + index_bits);
  }
  return v;
}

Optional<NggPrimitive> decode_ngg_prim_export(const IsaTarget& t, uint32_t v) {
  if (below(t, GfxLevel::Gfx10) || gfx12_5(t) || t.level == GfxLevel::Gfx13) [[unlikely]] return {};
  const bool gfx12 = t.level == GfxLevel::Gfx12;
  const uint32_t stride = gfx12 ? 9u : 10u;
  const uint32_t index_bits = gfx12 ? 8u : 9u;
  NggPrimitive p;
  for (uint32_t i = 0; i < 3; ++i) {
    p.vertex[i] = static_cast<uint16_t>((v >> (stride * i)) & ((1u << index_bits) - 1u));
    p.edge[i] = ((v >> (stride * i + index_bits)) & 1u) != 0;
  }
  p.null = (v >> 31) != 0;
  return p;
}

Optional<NggAllocation> ngg_allocation(const IsaTarget& t, uint32_t vertices, uint32_t primitives) {
  if (below(t, GfxLevel::Gfx10) || gfx12_5(t) || t.level == GfxLevel::Gfx13) [[unlikely]] return {};
  NggAllocation a;
  a.vertices = static_cast<uint16_t>(vertices);
  a.primitives = static_cast<uint16_t>(primitives);
  if (vertices > 0xFFFF || primitives > 0xFFFF) [[unlikely]] return {};
  if (vertices == 0 || primitives == 0) {
    // If either count is 0 both must be (11.6). On GFX10 a group with no primitives can hang the GPU: allocate one of each and export
    // a degenerate triangle instead.
    const bool gfx10 = t.level == GfxLevel::Gfx10;
    a.vertices = gfx10 ? 1 : 0;
    a.primitives = gfx10 ? 1 : 0;
    a.degenerate = gfx10;
  }
  const Optional<uint32_t> m0 = gs_alloc_req_m0(a.vertices, a.primitives);
  if (!m0) [[unlikely]] return {};
  a.m0 = *m0;
  return a;
}

Optional<uint32_t> ngg_max_primitives(const IsaTarget& t) {
  switch (t.level) {
    case GfxLevel::Gfx10:
    case GfxLevel::Gfx10_3: return 256u;
    case GfxLevel::Gfx11:
    case GfxLevel::Gfx11_5: return 252u;
    case GfxLevel::Gfx12: return 256u;
    default: return {};
  }
}

ProgramStatus check_workgroup(const IsaTarget& t, WorkgroupKind kind, uint32_t x, uint32_t y, uint32_t z, bool wave32) {
  if (kind == WorkgroupKind::Ngg && (below(t, GfxLevel::Gfx10) || gfx12_5(t))) [[unlikely]] return ProgramStatus::NotOnLevel;
  const IsaLimits lim = limits(t);
  if (wave32 ? !lim.wave32 : !lim.wave64) [[unlikely]] return ProgramStatus::NotAllowed;
  if (x == 0 || y == 0 || z == 0) [[unlikely]] return ProgramStatus::NotAllowed;
  const uint32_t max = kind == WorkgroupKind::Ngg ? 256u : 1024u;
  // Each factor is checked before the multiplication so the product cannot wrap.
  if (x > max || y > max || z > max) [[unlikely]] return ProgramStatus::TooMany;
  if (x * y > max || x * y * z > max) [[unlikely]] return ProgramStatus::TooMany;
  return ProgramStatus::Ok;
}

uint32_t waves_per_workgroup(uint32_t threads, bool wave32) {
  const uint32_t lanes = wave32 ? 32u : 64u;
  return threads / lanes + (threads % lanes != 0);
}

ProgramStatus build_compute_num_threads(const IsaTarget& t, uint32_t x, uint32_t y, uint32_t z, ComputeThreadRegisters* out,
                                        ProgramError* error) {
  const Optional<RegLevel> level = layout_level(t, HwStage::Cs);
  if (!level) [[unlikely]] return ProgramStatus::NotOnLevel;
  const ShaderReg regs[3] = {ShaderReg::ComputeNumThreadX, ShaderReg::ComputeNumThreadY, ShaderReg::ComputeNumThreadZ};
  const uint32_t sizes[3] = {x, y, z};
  RegWrite writes[3];
  for (uint32_t i = 0; i < 3; ++i) {
    RegisterBuilder b(regs[i], *level);
    b.set(RegField::NumThreadFull, sizes[i]);
    if (!b.value()) [[unlikely]] {
      if (error) *error = ProgramError{regs[i], b.failed_field(), b.status()};
      return ProgramStatus::Register;
    }
    writes[i] = RegWrite{b.address(), *b.value(), regs[i]};
  }
  *out = ComputeThreadRegisters{writes[0], writes[1], writes[2]};
  return ProgramStatus::Ok;
}

}  // namespace hardware::amd_isa
