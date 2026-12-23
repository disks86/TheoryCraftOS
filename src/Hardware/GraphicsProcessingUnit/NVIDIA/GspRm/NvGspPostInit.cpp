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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPostInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using P = NvGspPostInitStatus;

// The static-info offsets a version places differently; everything else is read through these.
struct StaticOffsets {
  uint32_t bytes, gr_caps, fb_regions, fb_length, l2, name, bar1, bar2, split_vas, max_pixels, client, device, subdevice;
  bool has_gpc;
  uint32_t gpc, tpc;
};

StaticOffsets static_offsets(NvGspVersion version) {
  if (version == NvGspVersion::R570) {
    namespace L = r570::GspStaticConfigInfo;
    return {L::kBytes,     L::kGrCapsBits,     L::kFbRegionInfoParams, L::kFbLength,     L::kL2CacheSize,
            L::kGpuNameString, L::kBar1PdeBase, L::kBar2PdeBase,   L::kBSplitVasBetweenServerClientRm, L::kDisplaylessMaxPixels,
            L::kHInternalClient, L::kHInternalDevice, L::kHInternalSubdevice, false, 0, 0};
  }
  namespace L = r535::GspStaticConfigInfo;
  return {L::kBytes,     L::kGrCapsBits,     L::kFbRegionInfoParams, L::kFbLength,     L::kL2CacheSize,
          L::kGpuNameString, L::kBar1PdeBase, L::kBar2PdeBase,   L::kBSplitVasBetweenServerClientRm, L::kDisplaylessMaxPixels,
          L::kHInternalClient, L::kHInternalDevice, L::kHInternalSubdevice, true, L::kGpcInfo, L::kTpcInfo};
}

void copy_name(ConstByteView field, char* out, uint32_t capacity) {
  uint32_t length = 0;
  while (length + 1 < capacity && length < field.size() && field[length] != 0) {
    out[length] = static_cast<char>(field[length]);
    ++length;
  }
  out[length] = 0;
}

NvGspPostInitResult fail(NvGspPostInitStep step, NvGspPostInitStatus status) {
  NvGspPostInitResult result;
  result.status = status;
  result.failed = step;
  return result;
}

NvGspPostInitResult rpc_fail(NvGspPostInitStep step, NvGspRpcStatus rpc, uint32_t rm_status) {
  NvGspPostInitResult result = fail(step, P::Rpc);
  result.rpc = rpc;
  result.rm_status = rm_status;
  return result;
}

}  // namespace

const char* nv_gsp_post_init_status_name(NvGspPostInitStatus status) {
  switch (status) {
    case P::Ok: return "ok";
    case P::Rpc: return "RPC failed";
    case P::BadReply: return "malformed reply";
    case P::Timeout: return "no GSP_INIT_DONE";
    case P::SequencerFailed: return "CPU sequencer failed";
  }
  return "unknown";
}

const char* nv_gsp_post_init_step_name(NvGspPostInitStep step) {
  switch (step) {
    case NvGspPostInitStep::None: return "none";
    case NvGspPostInitStep::InitDone: return "GSP_INIT_DONE";
    case NvGspPostInitStep::StaticInfo: return "GET_GSP_STATIC_INFO";
    case NvGspPostInitStep::GpcInfo: return "GET_FERMI_GPC_INFO";
    case NvGspPostInitStep::TpcInfo: return "GET_FERMI_TPC_INFO";
    case NvGspPostInitStep::Memsys: return "MEMSYS_GET_STATIC_CONFIG";
    case NvGspPostInitStep::IntrTable: return "INTR_GET_KERNEL_TABLE";
  }
  return "unknown";
}

uint64_t NvGspStaticInfo::usable_vram() const {
  uint64_t total = 0;
  for (uint32_t i = 0; i < region_count && i < kMaxFbRegions; ++i) {
    const NvGspFbRegion& r = regions[i];
    if (r.usable()) total += r.limit - r.base + 1;
  }
  return total;
}

bool nv_gsp_parse_static_info(NvGspVersion version, ConstByteView reply, NvGspStaticInfo* out) {
  *out = NvGspStaticInfo{};
  const StaticOffsets o = static_offsets(version);
  if (reply.size() < o.bytes) [[unlikely]] return false;
  namespace FB = r535::NV2080_CTRL_CMD_FB_GET_FB_REGION_INFO_PARAMS;   // the same in both versions
  namespace R = r535::NV2080_CTRL_CMD_FB_GET_FB_REGION_FB_REGION_INFO;
  const uint32_t count = get32(reply, o.fb_regions + FB::kNumFBRegions);
  if (count > kMaxFbRegions) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView r = reply.subview(o.fb_regions + FB::kFbRegion + uint64_t{i} * R::kBytes, R::kBytes);
    NvGspFbRegion& region = out->regions[i];
    region.base = get64(r, R::kBase);
    region.limit = get64(r, R::kLimit);
    region.reserved = get64(r, R::kReserved);
    region.performance = get32(r, R::kPerformance);
    region.compressed = get8(r, R::kSupportCompressed) != 0;
    region.iso = get8(r, R::kSupportISO) != 0;
    region.protected_region = get8(r, R::kBProtected) != 0;
    // A region ends at or after its start, and the last byte + 1 cannot wrap.
    if (region.limit < region.base || region.limit == UINT64_MAX) [[unlikely]] return false;
  }
  out->region_count = count;
  out->internal_client = get32(reply, o.client);
  out->internal_device = get32(reply, o.device);
  out->internal_subdevice = get32(reply, o.subdevice);
  out->bar1_pde_base = get64(reply, o.bar1);
  out->bar2_pde_base = get64(reply, o.bar2);
  out->fb_length = get64(reply, o.fb_length);
  out->l2_cache_size = get32(reply, o.l2);
  (void)ByteView(out->gr_caps, sizeof(out->gr_caps)).copy_from(reply.subview(o.gr_caps, sizeof(out->gr_caps)));
  copy_name(reply.subview(o.name, 64), out->gpu_name, sizeof(out->gpu_name));
  out->displayless_max_pixels = get64(reply, o.max_pixels);
  out->split_vas = get8(reply, o.split_vas) != 0;
  if (o.has_gpc) {
    namespace T = r535::NV2080_CTRL_GPU_GET_FERMI_TPC_INFO_PARAMS;
    out->gpc_mask = get32(reply, o.gpc);
    for (uint32_t gpc = 0; gpc < kMaxGpcs; ++gpc) {
      if ((out->gpc_mask >> gpc & 1u) != 0) out->tpc_mask[gpc] = get32(reply, o.tpc + uint64_t{gpc} * T::kBytes + T::kTpcMask);
    }
  }
  return true;
}

bool nv_gsp_parse_memsys_config(ConstByteView p, NvGspMemsysConfig* out) {
  namespace L = r535::NV2080_CTRL_INTERNAL_MEMSYS_GET_STATIC_CONFIG_PARAMS;   // 570.144 keeps the layout
  *out = NvGspMemsysConfig{};
  if (p.size() < L::kBytes) [[unlikely]] return false;
  out->one_to_one_comptag = get8(p, L::kBOneToOneComptagLineAllocation) != 0;
  out->one_to_four_comptag = get8(p, L::kBUseOneToFourComptagLineAllocation) != 0;
  out->raw_mode_comptag = get8(p, L::kBUseRawModeComptaglineAllocation) != 0;
  out->disable_compbit_backing = get8(p, L::kBDisableCompbitBacking) != 0;
  out->disable_post_l2_compression = get8(p, L::kBDisablePostL2Compression) != 0;
  out->ecc_fbpa = get8(p, L::kBEnabledEccFBPA) != 0;
  out->l2_prefill = get8(p, L::kBL2PreFill) != 0;
  out->l2_cache_size = get64(p, L::kL2CacheSize);
  out->fbpa_present = get8(p, L::kBFbpaPresent) != 0;
  out->compr_page_size = get32(p, L::kComprPageSize);
  out->compr_page_shift = get32(p, L::kComprPageShift);
  out->ram_type = get32(p, L::kRamType);
  out->ltc_count = get32(p, L::kLtcCount);
  out->lts_per_ltc = get32(p, L::kLtsPerLtcCount);
  return true;
}

bool nv_gsp_parse_intr_table(ConstByteView p, NvGspIntrTable* out) {
  namespace L = r535::NV2080_CTRL_INTERNAL_INTR_GET_KERNEL_TABLE_PARAMS;   // 570.144 keeps the layout
  namespace E = r535::NV2080_CTRL_INTERNAL_INTR_GET_KERNEL_TABLE_ENTRY;
  out->count = 0;
  if (p.size() < L::kBytes) [[unlikely]] return false;
  const uint32_t count = get32(p, L::kTableLen);
  if (count > kMaxIntrEntries) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView e = p.subview(L::kTable + uint64_t{i} * E::kBytes, E::kBytes);
    out->entries[i] = {get16(e, E::kEngineIdx), get32(e, E::kPmcIntrMask), get32(e, E::kVectorStall), get32(e, E::kVectorNonStall)};
  }
  out->count = count;
  return true;
}

bool nv_gsp_find_gsp_vector(NvGspVersion version, const NvGspIntrTable& table, uint32_t* vector) {
  const uint64_t gsp = version == NvGspVersion::R535 ? r535::MC_ENGINE_IDX_GSP : r570::MC_ENGINE_IDX_GSP;
  for (uint32_t i = 0; i < table.count && i < kMaxIntrEntries; ++i) {
    if (table.entries[i].engine == gsp) {
      *vector = table.entries[i].stall;
      return true;
    }
  }
  return false;
}

NvGspPostInitResult nv_gsp_wait_init_done(NvGspRpc& rpc, NvGspEventRouter& router, driver::ITimeSource& time, uint64_t timeout_us) {
  NvGspRpcStatus drained = NvGspRpcStatus::Ok;
  const bool decided = driver::IRegisterSpace::poll(time, timeout_us, NvGspRpc::kPollIntervalUs, [&] {
    drained = rpc.drain();
    return drained != NvGspRpcStatus::Ok || router.sequencer_failed() || router.init_done();
  });
  if (drained != NvGspRpcStatus::Ok) [[unlikely]] return rpc_fail(NvGspPostInitStep::InitDone, drained, 0);
  if (router.sequencer_failed()) [[unlikely]] {
    NvGspPostInitResult result = fail(NvGspPostInitStep::InitDone, P::SequencerFailed);
    result.sequencer = router.last_sequencer().status;
    return result;
  }
  if (!decided || !router.init_done()) [[unlikely]] return fail(NvGspPostInitStep::InitDone, P::Timeout);
  return NvGspPostInitResult{};
}

NvGspPostInitResult nv_gsp_post_init(NvGspRpc& rpc, NvGspEventRouter& router, NvGspFalcon& gsp, driver::ITimeSource& time, NvGspPostInitInfo* out) {
  out->memsys_valid = false;
  out->gsp_vector_valid = false;
  out->fw_wpr_layout_valid = false;
  out->fw_non_wpr_heap_offset = out->fw_frts_offset = 0;
  out->intr.count = 0;
  // Step 1 of 7.2 step 8: INIT_DONE.
  NvGspPostInitResult result = nv_gsp_wait_init_done(rpc, router, time);
  if (!result.ok()) [[unlikely]] return result;
  const NvGspVersion version = rpc.version();

  // 7.5 step 1: static information.
  ByteBuffer buffer(rpc.allocator());
  const StaticOffsets o = static_offsets(version);
  if (!buffer.put_zeros(o.bytes)) [[unlikely]] return rpc_fail(NvGspPostInitStep::StaticInfo, NvGspRpcStatus::OutOfMemory, 0);
  ByteBuffer reply(rpc.allocator());
  const NvGspRpcStatus sent = rpc.call(Rpc::GetGspStaticInfo, buffer.view(), NvGspWait::Reply, &reply);
  if (sent != NvGspRpcStatus::Ok) [[unlikely]] return rpc_fail(NvGspPostInitStep::StaticInfo, sent, 0);
  NvGspStaticInfo& info = out->static_info;
  if (!nv_gsp_parse_static_info(version, reply.view(), &info)) [[unlikely]] return fail(NvGspPostInitStep::StaticInfo, P::BadReply);
  const uint32_t client = info.internal_client, subdevice = info.internal_subdevice;
  if (version == NvGspVersion::R570) {
    // (nv_gsp_parse_static_info checked that the reply covers the whole structure, fwWprLayoutOffset included.)
    namespace S = r570::GspStaticConfigInfo;
    namespace F = r570::FW_WPR_LAYOUT_OFFSET;
    out->fw_non_wpr_heap_offset = get64(reply.view(), S::kFwWprLayoutOffset + F::kNonWprHeapOffset);
    out->fw_frts_offset = get64(reply.view(), S::kFwWprLayoutOffset + F::kFrtsOffset);
    out->fw_wpr_layout_valid = true;
  }

  if (version == NvGspVersion::R570) {
    // 7.5 step 2: GPC and TPC masks, the memory-system configuration.
    uint8_t gpc[r570::NV2080_CTRL_GPU_GET_FERMI_GPC_INFO_PARAMS::kBytes] = {};
    NvGspRmResult rm = nv_gsp_rm_control(rpc, client, subdevice, static_cast<uint32_t>(r570::NV2080_CTRL_CMD_GPU_GET_FERMI_GPC_INFO), ByteView(gpc, sizeof(gpc)));
    if (!rm.ok()) [[unlikely]] return rpc_fail(NvGspPostInitStep::GpcInfo, rm.status, rm.rm_status);
    info.gpc_mask = get32(ConstByteView(gpc, sizeof(gpc)), r570::NV2080_CTRL_GPU_GET_FERMI_GPC_INFO_PARAMS::kGpcMask);
    for (uint32_t index = 0; index < kMaxGpcs; ++index) {
      if ((info.gpc_mask >> index & 1u) == 0) continue;
      namespace T = r570::NV2080_CTRL_GPU_GET_FERMI_TPC_INFO_PARAMS;
      uint8_t tpc[T::kBytes] = {};
      put32(ByteView(tpc, sizeof(tpc)), T::kGpcId, index);
      rm = nv_gsp_rm_control(rpc, client, subdevice, static_cast<uint32_t>(r570::NV2080_CTRL_CMD_GPU_GET_FERMI_TPC_INFO), ByteView(tpc, sizeof(tpc)));
      if (!rm.ok()) [[unlikely]] return rpc_fail(NvGspPostInitStep::TpcInfo, rm.status, rm.rm_status);
      info.tpc_mask[index] = get32(ConstByteView(tpc, sizeof(tpc)), T::kTpcMask);
    }
    uint8_t memsys[r570::NV2080_CTRL_INTERNAL_MEMSYS_GET_STATIC_CONFIG_PARAMS::kBytes] = {};
    rm = nv_gsp_rm_control(rpc, client, subdevice, static_cast<uint32_t>(r570::NV2080_CTRL_CMD_INTERNAL_MEMSYS_GET_STATIC_CONFIG), ByteView(memsys, sizeof(memsys)));
    if (!rm.ok()) [[unlikely]] return rpc_fail(NvGspPostInitStep::Memsys, rm.status, rm.rm_status);
    if (!nv_gsp_parse_memsys_config(ConstByteView(memsys, sizeof(memsys)), &out->memsys)) [[unlikely]] return fail(NvGspPostInitStep::Memsys, P::BadReply);
    out->memsys_valid = true;
  }

  // 7.5 step 3: the interrupt table, and the GSP's own vector.
  buffer.clear();
  if (!buffer.put_zeros(r535::NV2080_CTRL_INTERNAL_INTR_GET_KERNEL_TABLE_PARAMS::kBytes)) [[unlikely]] {
    return rpc_fail(NvGspPostInitStep::IntrTable, NvGspRpcStatus::OutOfMemory, 0);
  }
  const uint32_t intr_cmd = static_cast<uint32_t>(version == NvGspVersion::R535 ? r535::NV2080_CTRL_CMD_INTERNAL_INTR_GET_KERNEL_TABLE
                                                                                : r570::NV2080_CTRL_CMD_INTERNAL_INTR_GET_KERNEL_TABLE);
  const NvGspRmResult rm = nv_gsp_rm_control(rpc, client, subdevice, intr_cmd, buffer.writable_view());
  if (!rm.ok()) [[unlikely]] return rpc_fail(NvGspPostInitStep::IntrTable, rm.status, rm.rm_status);
  if (!nv_gsp_parse_intr_table(buffer.view(), &out->intr)) [[unlikely]] return fail(NvGspPostInitStep::IntrTable, P::BadReply);
  out->gsp_vector_valid = nv_gsp_find_gsp_vector(version, out->intr, &out->gsp_vector);

  // 7.5 step 4: a SWGEN0 latched during the boot.
  gsp.write(reg::kFalconIrqsclr, reg::kIrqSwgen0);
  return result;
}

}  // namespace hardware::nv_gsp
