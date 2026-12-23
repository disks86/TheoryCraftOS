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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {

namespace {

using S = NvGspRpcStatus;

NvGspRmResult fail(S status) {
  NvGspRmResult result;
  result.status = status;
  return result;
}

uint32_t u32(uint64_t value) { return static_cast<uint32_t>(value); }

// engineData[] indices (10.6).
constexpr uint32_t kDataEngineDesc = 0, kDataRmType = 2, kDataRunlist = 3, kDataFaultId = 4, kDataInstance = 10, kDataRunlistPri = 11,
                   kDataRunlistEngine = 13, kDataChramPri = 14;
constexpr uint32_t kMaxDeviceInfoEntriesPerPage = static_cast<uint32_t>(r535::NV2080_CTRL_FIFO_GET_DEVICE_INFO_TABLE_MAX_ENTRIES);

// The rows of the table in 11.1, in NvGspGrBuffer order: properties engine ID (index into the reply), promote ID, global, initialise,
// read-only. UNRESTRICTED_PRIV_ACCESS_MAP repeats PRIV_ACCESS_MAP's properties.
struct GrRow {
  uint32_t property;
  uint16_t promote;
  bool global, initialise, read_only;
};
constexpr GrRow kGrRows[kGrBufferCount] = {
    {0x00, 0, false, true, false},   // MAIN
    {0x10, 2, false, true, false},   // PATCH
    {0x11, 3, true, false, false},   // BUNDLE_CB
    {0x0d, 4, true, false, false},   // PAGEPOOL
    {0x13, 5, true, false, false},   // ATTRIBUTE_CB
    {0x14, 6, true, false, false},   // RTV_CB_GLOBAL
    {0x17, 9, true, true, false},    // FECS_EVENT
    {0x18, 10, true, true, true},    // PRIV_ACCESS_MAP
    {0x18, 11, true, true, true},    // UNRESTRICTED_PRIV_ACCESS_MAP
};
constexpr uint64_t kMainHeaderBytes = 64 * kGspPageBytes;   // MAIN grows by 64 pages for the per-subcontext headers
constexpr uint32_t kPhysAttrInitialise = 4;

uint64_t next_power_of_two(uint64_t value) {
  if (value <= 1) return 1;
  if (value > (1ull << 63)) [[unlikely]] return 0;
  return 1ull << (64 - __builtin_clzll(value - 1));
}

bool is_priv_access_map(uint32_t index) {
  return index == static_cast<uint32_t>(NvGspGrBuffer::PrivAccessMap) || index == static_cast<uint32_t>(NvGspGrBuffer::UnrestrictedPrivAccessMap);
}

}  // namespace

// --- 10.6 device info

const NvGspEngine* NvGspDeviceInfo::find(uint32_t nv2080_type) const {
  for (uint32_t i = 0; i < engine_count && i < kMaxDeviceEngines; ++i) {
    if (engines[i].nv2080_type == nv2080_type) return &engines[i];
  }
  return nullptr;
}

const NvGspRunlist* NvGspDeviceInfo::runlist(uint32_t id) const {
  for (uint32_t i = 0; i < runlist_count && i < kMaxRunlists; ++i) {
    if (runlists[i].id == id) return &runlists[i];
  }
  return nullptr;
}

uint32_t nv_gsp_first_chid(NvGspVersion version) { return version == NvGspVersion::R570 ? 1u : 0u; }

uint32_t nv_gsp_grce_mask(const NvGspChip& chip, driver::IRegisterSpace& bar0) {
  if (chip.family != NvGspFamily::Gb20x) return 0;
  const uint32_t value = bar0.read32(reg::kCeGrceMaskGb202);
  if (value == 0xffffffffu) [[unlikely]] return 0;   // a dead device: no copy engine is taken for a graphics one
  return value & 0x3ffu;
}

bool nv_gsp_parse_device_info_page(NvGspVersion version, ConstByteView page, NvGspDeviceInfo* out, uint32_t* entries, bool* more) {
  namespace T = r535::NV2080_CTRL_FIFO_GET_DEVICE_INFO_TABLE_PARAMS;   // the same in 570.144
  namespace E = r535::NV2080_CTRL_FIFO_DEVICE_ENTRY;
  if (page.size() < T::kBytes) [[unlikely]] return false;
  const uint32_t count = get32(page, T::kNumEntries);
  if (count > kMaxDeviceInfoEntriesPerPage) [[unlikely]] return false;
  *entries = count;
  *more = get8(page, T::kBMore) != 0;
  const uint32_t sw = nv_gsp_rm_engine_type_sw(version);
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView e = page.subview(T::kEntries + uint64_t{i} * E::kBytes, E::kBytes);
    const auto data = [&](uint32_t index) { return get32(e, E::kEngineData + uint64_t{index} * 4); };
    const uint32_t rm_type = data(kDataRmType);
    if (rm_type == sw) {
      ++out->skipped_sw;
      continue;
    }
    const Optional<uint32_t> nv2080 = nv_gsp_nv2080_engine_type(version, rm_type);
    if (!nv2080.has_value()) {
      ++out->skipped_unknown;   // 10.6: an RM engine type the driver does not know
      continue;
    }
    if (out->engine_count >= kMaxDeviceEngines) [[unlikely]] return false;
    NvGspEngine& engine = out->engines[out->engine_count++];
    engine = NvGspEngine{};
    engine.engine_desc = data(kDataEngineDesc);
    engine.rm_type = rm_type;
    engine.nv2080_type = nv2080.value();
    engine.id = nv_gsp_engine_id(version, engine.nv2080_type);
    engine.runlist = data(kDataRunlist);
    engine.mmu_fault_id = data(kDataFaultId);
    engine.instance = data(kDataInstance);
    engine.runlist_engine_id = data(kDataRunlistEngine);
    for (uint32_t c = 0; c < 16; ++c) {
      const uint8_t ch = get8(e, E::kEngineName + c);
      if (ch == 0) break;
      engine.name[c] = (ch >= 0x20 && ch < 0x7f) ? static_cast<char>(ch) : '?';
    }
    // The runlist (built from entries 3 and 11; 14 kept for the CHRAM).
    NvGspRunlist* runlist = nullptr;
    for (uint32_t r = 0; r < out->runlist_count; ++r) {
      if (out->runlists[r].id == engine.runlist) runlist = &out->runlists[r];
    }
    if (runlist == nullptr) {
      if (out->runlist_count >= kMaxRunlists) [[unlikely]] return false;
      runlist = &out->runlists[out->runlist_count++];
      *runlist = NvGspRunlist{};
      runlist->id = engine.runlist;
      runlist->pri_base = data(kDataRunlistPri);
      runlist->chram_pri_base = data(kDataChramPri);
    }
    runlist->engines |= 1ull << (out->engine_count - 1);
    runlist->has_gr |= engine.id.kind == NvGspEngineKind::Graphics;
  }
  return true;
}

NvGspDeviceInfoResult nv_gsp_get_device_info(NvGspRpc& rpc, uint32_t client, uint32_t subdevice, uint32_t grce_mask, NvGspDeviceInfo* out) {
  namespace T = r535::NV2080_CTRL_FIFO_GET_DEVICE_INFO_TABLE_PARAMS;
  *out = NvGspDeviceInfo{};
  NvGspDeviceInfoResult result;
  ByteBuffer page(rpc.allocator());
  if (!page.put_zeros(T::kBytes)) [[unlikely]] {
    result.status = NvGspDeviceInfoStatus::Rpc;
    result.rm.status = S::OutOfMemory;
    return result;
  }
  uint32_t base = 0;
  for (uint32_t round = 0;; ++round) {
    if (round >= kMaxDeviceInfoPages) [[unlikely]] {
      result.status = NvGspDeviceInfoStatus::TooMany;
      return result;
    }
    page.writable_view().fill(0);
    put32(page.writable_view(), T::kBaseIndex, base);
    result.rm = nv_gsp_rm_control(rpc, client, subdevice, static_cast<uint32_t>(r535::NV2080_CTRL_CMD_FIFO_GET_DEVICE_INFO_TABLE), page.writable_view());
    if (!result.rm.ok()) [[unlikely]] {
      result.status = NvGspDeviceInfoStatus::Rpc;
      return result;
    }
    uint32_t entries = 0;
    bool more = false;
    if (!nv_gsp_parse_device_info_page(rpc.version(), page.view(), out, &entries, &more)) [[unlikely]] {
      result.status = out->engine_count >= kMaxDeviceEngines || out->runlist_count >= kMaxRunlists ? NvGspDeviceInfoStatus::TooMany
                                                                                                     : NvGspDeviceInfoStatus::BadReply;
      return result;
    }
    if (!more) break;
    if (entries == 0) [[unlikely]] {   // "more" without progress would loop forever
      result.status = NvGspDeviceInfoStatus::BadReply;
      return result;
    }
    base += entries;
  }
  // GB20x: drop a graphics copy engine whose runlist carries no GR engine (10.6).
  if (grce_mask != 0) {
    uint32_t kept = 0;
    uint32_t remap[kMaxDeviceEngines];
    for (uint32_t i = 0; i < out->engine_count; ++i) {
      const NvGspEngine& engine = out->engines[i];
      const NvGspRunlist* runlist = out->runlist(engine.runlist);
      const bool grce = engine.id.kind == NvGspEngineKind::Copy && engine.id.instance < 10 && (grce_mask >> engine.id.instance & 1u) != 0;
      if (grce && runlist != nullptr && !runlist->has_gr) {
        ++out->skipped_grce;
        remap[i] = kMaxDeviceEngines;
        continue;
      }
      remap[i] = kept;
      if (kept != i) out->engines[kept] = engine;
      ++kept;
    }
    // Rebuild the runlist engine masks, and drop runlists left without engines.
    uint32_t runlists = 0;
    for (uint32_t r = 0; r < out->runlist_count; ++r) {
      NvGspRunlist runlist = out->runlists[r];
      uint64_t engines = 0;
      for (uint32_t i = 0; i < kMaxDeviceEngines; ++i) {
        if ((runlist.engines >> i & 1u) != 0 && remap[i] < kMaxDeviceEngines) engines |= 1ull << remap[i];
      }
      if (engines == 0) continue;
      runlist.engines = engines;
      out->runlists[runlists++] = runlist;
    }
    out->engine_count = kept;
    out->runlist_count = runlists;
  }
  return result;
}

// --- 10.6 channels

bool nv_gsp_channel_config_valid(NvGspVersion version, const NvGspChannelConfig& c) {
  if (c.chid >= kMaxChannels || c.chid < nv_gsp_first_chid(version) || c.runqueue > 1) [[unlikely]] return false;
  if (c.gpfifo_bytes == 0 || c.gpfifo_bytes % 8 != 0 || c.gpfifo_bytes / 8 > UINT32_MAX) [[unlikely]] return false;
  if (c.inst_size == 0 || c.userd_size == 0 || c.mthdbuf_size == 0 || c.vaspace == 0) [[unlikely]] return false;
  return true;
}

bool nv_gsp_channel_params(NvGspVersion version, const NvGspChannelConfig& c, ByteBuffer* out) {
  namespace P = r535::NV_CHANNEL_ALLOC_PARAMS;   // 570.144 appends tpcConfigID (0); every other offset is the same
  namespace M = r535::NV_MEMORY_DESC_PARAMS;
  static_assert(P::kInternalFlags == r570::NV_CHANNEL_ALLOC_PARAMS::kInternalFlags && P::kMthdbufMem == r570::NV_CHANNEL_ALLOC_PARAMS::kMthdbufMem);
  out->clear();
  if (!nv_gsp_channel_config_valid(version, c)) [[unlikely]] return false;
  const uint32_t bytes = version == NvGspVersion::R535 ? P::kBytes : r570::NV_CHANNEL_ALLOC_PARAMS::kBytes;
  if (!out->put_zeros(bytes)) [[unlikely]] return false;
  const ByteView p = out->writable_view();
  put64(p, P::kGpFifoOffset, c.gpfifo_va);
  put32(p, P::kGpFifoEntries, static_cast<uint32_t>(c.gpfifo_bytes / 8));
  const uint32_t flags = r535::NVOS04_FLAGS_CHANNEL_TYPE.place(u32(r535::NVOS04_FLAGS_CHANNEL_TYPE_PHYSICAL)) |
                         r535::NVOS04_FLAGS_GROUP_CHANNEL_RUNQUEUE.place(c.runqueue) |
                         r535::NVOS04_FLAGS_PRIVILEGED_CHANNEL.place(c.privileged ? 1u : 0u) |
                         r535::NVOS04_FLAGS_CHANNEL_USERD_INDEX_VALUE.place(c.chid % 8) |
                         r535::NVOS04_FLAGS_CHANNEL_USERD_INDEX_FIXED.place(u32(r535::NVOS04_FLAGS_CHANNEL_USERD_INDEX_FIXED_FALSE)) |
                         r535::NVOS04_FLAGS_CHANNEL_USERD_INDEX_PAGE_VALUE.place(c.chid / 8) |
                         r535::NVOS04_FLAGS_CHANNEL_USERD_INDEX_PAGE_FIXED.place(u32(r535::NVOS04_FLAGS_CHANNEL_USERD_INDEX_PAGE_FIXED_TRUE));
  put32(p, P::kFlags, flags);
  put32(p, P::kHVASpace, c.vaspace);
  put32(p, P::kEngineType, c.engine_type);
  const auto desc = [&](uint64_t at, uint64_t base, uint64_t size, uint32_t space, uint32_t cache) {
    put64(p, at + M::kBase, base);
    put64(p, at + M::kSize, size);
    put32(p, at + M::kAddressSpace, space);
    put32(p, at + M::kCacheAttrib, cache);
  };
  desc(P::kInstanceMem, c.inst_address, c.inst_size, 2, 1);
  desc(P::kUserdMem, c.userd_address, c.userd_size, 2, 1);
  desc(P::kRamfcMem, c.inst_address, kRamfcBytes, 2, 1);
  desc(P::kMthdbufMem, c.mthdbuf_address, c.mthdbuf_size, 1, 0);
  const uint32_t internal =
      r535::NV_KERNELCHANNEL_ALLOC_INTERNALFLAGS_PRIVILEGE.place(u32(c.privileged ? r535::NV_KERNELCHANNEL_ALLOC_INTERNALFLAGS_PRIVILEGE_ADMIN
                                                                                 : r535::NV_KERNELCHANNEL_ALLOC_INTERNALFLAGS_PRIVILEGE_USER)) |
      r535::NV_KERNELCHANNEL_ALLOC_INTERNALFLAGS_ERROR_NOTIFIER_TYPE.place(u32(r535::NV_KERNELCHANNEL_ALLOC_INTERNALFLAGS_ERROR_NOTIFIER_TYPE_NONE)) |
      r535::NV_KERNELCHANNEL_ALLOC_INTERNALFLAGS_ECC_ERROR_NOTIFIER_TYPE.place(u32(r535::NV_KERNELCHANNEL_ALLOC_INTERNALFLAGS_ECC_ERROR_NOTIFIER_TYPE_NONE));
  put32(p, P::kInternalFlags, internal);
  return true;
}

uint32_t nv_gsp_doorbell_token(NvGspFamily family, uint32_t runlist, uint32_t chid) {
  const uint32_t token = (runlist << 16) | (chid & 0xffffu);
  return token | (family == NvGspFamily::Gb20x ? 1u << 30 : 0u);
}

NvGspRmResult nv_gsp_method_buffer_size(NvGspRmClient& client, uint32_t* bytes) {
  uint8_t params[r535::NV2080_CTRL_CE_GET_FAULT_METHOD_BUFFER_SIZE_PARAMS::kBytes] = {};
  const NvGspRmResult result =
      client.control(client.subdevice(), static_cast<uint32_t>(r535::NV2080_CTRL_CMD_CE_GET_FAULT_METHOD_BUFFER_SIZE), ByteView(params, sizeof(params)));
  if (result.ok()) *bytes = get32(ConstByteView(params, sizeof(params)), r535::NV2080_CTRL_CE_GET_FAULT_METHOD_BUFFER_SIZE_PARAMS::kSize);
  return result;
}

NvGspChannelResult nv_gsp_alloc_channel(NvGspRmClient& client, NvGspFamily family, const NvGspChannelConfig& config) {
  NvGspChannelResult result;
  ByteBuffer params(client.rpc().allocator());
  if (!nv_gsp_channel_config_valid(client.rpc().version(), config)) [[unlikely]] {
    result.failed = NvGspChannelStep::Params;
    result.rm.status = S::InvalidArgument;
    return result;
  }
  if (!nv_gsp_channel_params(client.rpc().version(), config, &params)) [[unlikely]] {
    result.failed = NvGspChannelStep::Params;
    result.rm.status = S::OutOfMemory;
    return result;
  }
  const uint32_t handle = config.handle != 0 ? config.handle : (kChannelHandleBase | config.chid);
  result.rm = client.alloc(client.device(), handle, nv_gsp_classes(family).gpfifo, params.view());
  if (!result.rm.ok()) [[unlikely]] {
    result.failed = NvGspChannelStep::Alloc;
    return result;
  }
  // Step 4: bind to the engine.
  uint8_t bind[r535::NVA06F_CTRL_BIND_PARAMS::kBytes] = {};
  put32(ByteView(bind, sizeof(bind)), r535::NVA06F_CTRL_BIND_PARAMS::kEngineType, config.engine_type);
  result.rm = client.control(handle, static_cast<uint32_t>(r535::NVA06F_CTRL_CMD_BIND), ByteView(bind, sizeof(bind)));
  if (!result.rm.ok()) [[unlikely]] {
    result.failed = NvGspChannelStep::Bind;
    (void)client.free(handle);
    return result;
  }
  // Step 5: scheduling.
  uint8_t schedule[r535::NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS::kBytes] = {};
  put8(ByteView(schedule, sizeof(schedule)), r535::NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS::kBEnable, 1);
  result.rm = client.control(handle, static_cast<uint32_t>(r535::NVA06F_CTRL_CMD_GPFIFO_SCHEDULE), ByteView(schedule, sizeof(schedule)));
  if (!result.rm.ok()) [[unlikely]] {
    result.failed = NvGspChannelStep::Schedule;
    (void)client.free(handle);
    return result;
  }
  result.handle = handle;
  result.doorbell_token = nv_gsp_doorbell_token(family, config.runlist, config.chid);
  return result;
}

// --- 10.7, 13

NvGspRmResult nv_gsp_get_falcon_context_sizes(NvGspRpc& rpc, NvGspInternal internal, NvGspDeviceInfo* info) {
  namespace F = r535::NV2080_CTRL_INTERNAL_GET_CONSTRUCTED_FALCON_INFO_PARAMS;
  namespace E = r535::NV2080_CTRL_INTERNAL_CONSTRUCTED_FALCON_INFO;
  static_assert(F::kBytes == r570::NV2080_CTRL_GPU_GET_CONSTRUCTED_FALCON_INFO_PARAMS::kBytes &&
                E::kCtxBufferSize == r570::NV2080_CTRL_GPU_CONSTRUCTED_FALCON_INFO::kCtxBufferSize);
  const uint32_t cmd = static_cast<uint32_t>(rpc.version() == NvGspVersion::R535 ? r535::NV2080_CTRL_CMD_INTERNAL_GET_CONSTRUCTED_FALCON_INFO
                                                                                  : r570::NV2080_CTRL_CMD_GPU_GET_CONSTRUCTED_FALCON_INFO);
  ByteBuffer params(rpc.allocator());
  if (!params.put_zeros(F::kBytes)) [[unlikely]] return fail(S::OutOfMemory);
  NvGspRmResult result = nv_gsp_rm_control(rpc, internal.client, internal.subdevice, cmd, params.writable_view());
  if (!result.ok()) [[unlikely]] return result;
  const ConstByteView p = params.view();
  const uint32_t count = get32(p, F::kNumConstructedFalcons);
  if (count > r535::NV2080_CTRL_CMD_INTERNAL_MAX_CONSTRUCTED_FALCONS) [[unlikely]] return fail(S::BadReply);
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView e = p.subview(F::kConstructedFalconsTable + uint64_t{i} * E::kBytes, E::kBytes);
    const uint32_t desc = get32(e, E::kEngDesc);
    for (uint32_t k = 0; k < info->engine_count && k < kMaxDeviceEngines; ++k) {
      if (info->engines[k].engine_desc == desc) info->engines[k].context_size = get32(e, E::kCtxBufferSize);
    }
  }
  return result;
}

NvGspRmResult nv_gsp_promote_engine_context(NvGspRmClient& client, uint32_t channel, uint32_t chid, uint32_t nv2080_type, uint64_t va, uint64_t bytes) {
  namespace P = r535::NV2080_CTRL_GPU_PROMOTE_CTX_PARAMS;
  if (bytes == 0) [[unlikely]] return fail(S::InvalidArgument);
  ByteBuffer params(client.rpc().allocator());
  if (!params.put_zeros(P::kBytes)) [[unlikely]] return fail(S::OutOfMemory);
  const ByteView p = params.writable_view();
  put32(p, P::kEngineType, nv2080_type);
  put32(p, P::kHClient, client.client());
  put32(p, P::kChID, chid);
  put32(p, P::kHChanClient, client.client());
  put32(p, P::kHObject, channel);
  put64(p, P::kVirtAddress, va);
  put64(p, P::kSize, bytes);
  put32(p, P::kEntryCount, 0);
  return client.control(client.subdevice(), static_cast<uint32_t>(r535::NV2080_CTRL_CMD_GPU_PROMOTE_CTX), p);
}

NvGspRmResult nv_gsp_alloc_engine_object(NvGspRmClient& client, NvGspFamily family, uint32_t channel, uint32_t handle, uint32_t nv2080_type) {
  const NvGspVersion version = client.rpc().version();
  const NvGspEngineId id = nv_gsp_engine_id(version, nv2080_type);
  const uint32_t class_id = nv_gsp_engine_class(family, id.kind);
  if (class_id == 0) [[unlikely]] return fail(S::InvalidArgument);
  ByteBuffer params(client.rpc().allocator());
  if (!nv_gsp_engine_object_params(version, nv2080_type, &params)) [[unlikely]] return fail(id.kind == NvGspEngineKind::Other ? S::InvalidArgument : S::OutOfMemory);
  return client.alloc(channel, handle, class_id, params.view());
}

// --- 11.1

uint64_t nv_gsp_gr_page_size(uint64_t bytes) {
  if (bytes >= (2ull << 20)) return 2ull << 20;
  if (bytes >= (64ull << 10)) return 64ull << 10;
  return kGspPageBytes;
}

bool nv_gsp_parse_gr_context_plan(NvGspVersion version, ConstByteView reply, NvGspGrContextPlan* out) {
  namespace I = r535::NV2080_CTRL_INTERNAL_ENGINE_CONTEXT_BUFFER_INFO;
  const uint32_t element = version == NvGspVersion::R535 ? r535::NV2080_CTRL_INTERNAL_STATIC_GR_CONTEXT_BUFFERS_INFO::kBytes
                                                         : r570::NV2080_CTRL_INTERNAL_STATIC_GR_CONTEXT_BUFFERS_INFO::kBytes;
  *out = NvGspGrContextPlan{};
  if (reply.size() < element) [[unlikely]] return false;   // element 0 is all that is used
  for (uint32_t i = 0; i < kGrBufferCount; ++i) {
    const GrRow& row = kGrRows[i];
    NvGspGrBufferPlan& plan = out->buffers[i];
    plan.promote_id = row.promote;
    plan.global = row.global;
    plan.initialise = row.initialise;
    plan.read_only = row.read_only;
    uint64_t size = get32(reply, uint64_t{row.property} * I::kBytes + I::kSize);
    if (size == 0) continue;   // not present on this chip: left out of every promote
    if (i == static_cast<uint32_t>(NvGspGrBuffer::Main)) size = align_up(size, kGspPageBytes) + kMainHeaderBytes;
    plan.size = size;
    plan.page_size = nv_gsp_gr_page_size(size);
    plan.alignment = i == static_cast<uint32_t>(NvGspGrBuffer::AttributeCb) ? next_power_of_two(size) : plan.page_size;
  }
  return true;
}

NvGspRmResult nv_gsp_get_gr_context_plan(NvGspRpc& rpc, NvGspInternal internal, NvGspGrContextPlan* out) {
  const uint32_t bytes = rpc.version() == NvGspVersion::R535 ? r535::NV2080_CTRL_INTERNAL_STATIC_GR_GET_CONTEXT_BUFFERS_INFO_PARAMS::kBytes
                                                             : r570::NV2080_CTRL_INTERNAL_STATIC_GR_GET_CONTEXT_BUFFERS_INFO_PARAMS::kBytes;
  ByteBuffer params(rpc.allocator());
  if (!params.put_zeros(bytes)) [[unlikely]] return fail(S::OutOfMemory);
  NvGspRmResult result = nv_gsp_rm_control(rpc, internal.client, internal.subdevice,
                                           static_cast<uint32_t>(r535::NV2080_CTRL_CMD_INTERNAL_STATIC_KGR_GET_CONTEXT_BUFFERS_INFO), params.writable_view());
  if (!result.ok()) [[unlikely]] return result;
  if (!nv_gsp_parse_gr_context_plan(rpc.version(), params.view(), out)) [[unlikely]] return fail(S::BadReply);
  return result;
}

NvGspRmResult NvGspGrContext::promote(NvGspRmClient& client, INvGspGpuMemory& memory, uint32_t channel, uint32_t chid, uint32_t vaspace,
                                      NvGspGrChannelBuffers* out) {
  namespace P = r535::NV2080_CTRL_GPU_PROMOTE_CTX_PARAMS;
  namespace E = r535::NV2080_CTRL_GPU_PROMOTE_CTX_BUFFER_ENTRY;
  *out = NvGspGrChannelBuffers{};
  out->vaspace = vaspace;
  const bool first = !globals_ready_;
  bool allocated_global[kGrBufferCount] = {};
  ByteBuffer params(client.rpc().allocator());
  if (!params.put_zeros(P::kBytes)) [[unlikely]] return fail(S::OutOfMemory);
  const ByteView p = params.writable_view();
  uint32_t count = 0;
  NvGspRmResult result;
  const auto undo = [&] {
    release_channel(memory, out);
    for (uint32_t i = 0; i < kGrBufferCount; ++i) {
      if (allocated_global[i]) {
        memory.free_vram(global_address_[i], plan_.buffers[i].size);
        global_allocated_[i] = false;
      }
    }
  };
  for (uint32_t i = 0; i < kGrBufferCount; ++i) {
    const NvGspGrBufferPlan& plan = plan_.buffers[i];
    if (plan.size == 0) continue;
    if (!first && i == static_cast<uint32_t>(NvGspGrBuffer::UnrestrictedPrivAccessMap)) continue;
    NvGspGrChannelBuffers::Entry& entry = out->entries[i];
    const bool allocate_now = first || !plan.global;
    uint64_t address = 0;
    if (allocate_now) {
      if (!memory.allocate_vram(plan.size, plan.page_size, &address)) [[unlikely]] {
        undo();
        return fail(S::OutOfMemory);
      }
      if (plan.global) {
        global_address_[i] = address;
        global_allocated_[i] = true;
        allocated_global[i] = true;
      } else {
        entry.owned = true;
      }
    } else {
      if (!global_allocated_[i]) [[unlikely]] {   // (the golden promote allocates every present buffer)
        undo();
        return fail(S::InvalidArgument);
      }
      address = global_address_[i];
    }
    entry.address = address;
    entry.bytes = plan.size;
    const ByteView e = p.subview(P::kPromoteEntry + uint64_t{count} * E::kBytes, E::kBytes);
    put16(e, E::kBufferId, plan.promote_id);
    if (plan.initialise && allocate_now) {
      put8(e, E::kBInitialize, 1);
      put64(e, E::kGpuPhysAddr, address);
      put64(e, E::kSize, plan.size);
      put32(e, E::kPhysAttr, kPhysAttrInitialise);
    }
    if (is_priv_access_map(i) && allocate_now) {
      put8(e, E::kBNonmapped, 1);   // no VA
    } else {
      uint64_t va = 0;
      if (!memory.map(vaspace, address, plan.size, plan.page_size, plan.alignment, plan.read_only, &va)) [[unlikely]] {
        undo();
        return fail(S::OutOfMemory);
      }
      entry.va = va;
      entry.mapped = true;
      put64(e, E::kGpuVirtAddr, va);
    }
    ++count;
  }
  if (count == 0 || count > r535::NV2080_CTRL_GPU_PROMOTE_CONTEXT_MAX_ENTRIES) [[unlikely]] {
    undo();
    return fail(S::InvalidArgument);
  }
  put32(p, P::kEngineType, kNv2080Gr0);
  put32(p, P::kHClient, client.client());
  put32(p, P::kChID, chid);
  put32(p, P::kHChanClient, client.client());
  put32(p, P::kHObject, channel);
  put32(p, P::kEntryCount, count);
  result = client.control(client.subdevice(), static_cast<uint32_t>(r535::NV2080_CTRL_CMD_GPU_PROMOTE_CTX), p);
  if (!result.ok()) [[unlikely]] {
    undo();
    return result;
  }
  if (first) globals_ready_ = true;
  return result;
}

void NvGspGrContext::release_channel(INvGspGpuMemory& memory, NvGspGrChannelBuffers* buffers) {
  for (NvGspGrChannelBuffers::Entry& entry : buffers->entries) {
    if (entry.mapped) memory.unmap(buffers->vaspace, entry.va, entry.bytes);
    if (entry.owned) memory.free_vram(entry.address, entry.bytes);
    entry = NvGspGrChannelBuffers::Entry{};
  }
}

void NvGspGrContext::release_globals(INvGspGpuMemory& memory) {
  for (uint32_t i = 0; i < kGrBufferCount; ++i) {
    if (global_allocated_[i]) memory.free_vram(global_address_[i], plan_.buffers[i].size);
    global_allocated_[i] = false;
    global_address_[i] = 0;
  }
  globals_ready_ = false;
}

namespace {

// Instance memory, RM-shared VA space and a GR0 channel laid out as 11.1 gives it for the golden and the scrubber channel.
struct GrChannelSetup {
  uint32_t vaspace = 0, channel = 0, object = 0, chid = 0;
  bool privileged = false;
  uint32_t method_buffer_bytes = 0;
  uint64_t inst_bytes = 0;
};

struct GrChannelState {
  uint64_t inst = 0;
  bool inst_allocated = false, vaspace_up = false, window_reserved = false, channel_up = false, object_up = false;
  NvGspGrChannelBuffers buffers;
};

NvGspRmResult bring_up(NvGspRmClient& client, NvGspFamily family, NvGspGrContext& gr, INvGspGpuMemory& memory, const GrChannelSetup& setup,
                       GrChannelState* state) {
  if (setup.method_buffer_bytes == 0 || setup.inst_bytes < 0x2000 + uint64_t{setup.method_buffer_bytes}) [[unlikely]] return fail(S::InvalidArgument);
  if (!memory.allocate_vram(setup.inst_bytes, kGspPageBytes, &state->inst)) [[unlikely]] return fail(S::OutOfMemory);
  state->inst_allocated = true;
  NvGspRmResult result = nv_gsp_alloc_vaspace(client, setup.vaspace, false);
  if (!result.ok()) [[unlikely]] return result;
  state->vaspace_up = true;
  NvGspPdeLevel levels[kMaxPdeLevels];
  uint32_t count = 0;
  if (!memory.reserve_rm_window(setup.vaspace, levels, &count) || count == 0 || count > kMaxPdeLevels) [[unlikely]] return fail(S::OutOfMemory);
  state->window_reserved = true;
  result = nv_gsp_copy_server_reserved_pdes(client, setup.vaspace, ArrayView<const NvGspPdeLevel>(levels, count));
  if (!result.ok()) [[unlikely]] return result;
  NvGspChannelConfig config;
  config.chid = setup.chid;
  config.privileged = setup.privileged;
  config.gpfifo_va = 0;
  config.gpfifo_bytes = kGspPageBytes;
  config.vaspace = setup.vaspace;
  config.engine_type = kNv2080Gr0;
  config.inst_address = state->inst;
  config.inst_size = 0x1000;
  config.userd_address = state->inst + 0x1000;
  config.userd_size = kUserdBytes;
  config.mthdbuf_address = state->inst + 0x2000;
  config.mthdbuf_size = setup.method_buffer_bytes;
  config.handle = setup.channel;
  const NvGspChannelResult channel = nv_gsp_alloc_channel(client, family, config);
  if (!channel.ok()) [[unlikely]] return channel.rm;
  state->channel_up = true;
  result = gr.promote(client, memory, setup.channel, setup.chid, setup.vaspace, &state->buffers);
  if (!result.ok()) [[unlikely]] return result;
  result = client.alloc(setup.channel, setup.object, nv_gsp_classes(family).threed, ConstByteView());
  if (!result.ok()) [[unlikely]] return result;
  state->object_up = true;
  return result;
}

// Frees in reverse: the 3D object, the channel, then (RM no longer uses them) the GR buffers, the VA space and the instance memory.
NvGspRmResult tear_down(NvGspRmClient& client, NvGspGrContext& gr, INvGspGpuMemory& memory, const GrChannelSetup& setup, GrChannelState* state) {
  NvGspRmResult first;
  const auto note = [&](const NvGspRmResult& r) {
    if (!r.ok() && first.ok()) first = r;
  };
  if (state->object_up) note(client.free(setup.object));
  if (state->channel_up) note(client.free(setup.channel));
  gr.release_channel(memory, &state->buffers);
  if (state->vaspace_up) note(client.free(setup.vaspace));
  if (state->window_reserved) memory.release_vaspace(setup.vaspace);
  if (state->inst_allocated) memory.free_vram(state->inst, setup.inst_bytes);
  *state = GrChannelState{};
  return first;
}

}  // namespace

NvGspRmResult nv_gsp_golden_context(NvGspRmClient& client, NvGspFamily family, NvGspGrContext& gr, INvGspGpuMemory& memory, const NvGspGoldenConfig& config) {
  if (gr.has_globals()) [[unlikely]] return fail(S::InvalidArgument);   // the golden channel is the first promote
  GrChannelSetup setup;
  setup.vaspace = kVaSpaceHandle;
  setup.channel = kChannelHandleBase;
  setup.object = kGrObjectHandle;
  setup.chid = nv_gsp_first_chid(client.rpc().version());
  setup.privileged = true;
  setup.method_buffer_bytes = config.method_buffer_bytes;
  setup.inst_bytes = kGoldenInstanceBytes;
  GrChannelState state;
  const NvGspRmResult result = bring_up(client, family, gr, memory, setup, &state);
  const NvGspRmResult down = tear_down(client, gr, memory, setup, &state);
  if (!result.ok()) [[unlikely]] {
    gr.release_globals(memory);   // a failed golden run leaves nothing behind
    return result;
  }
  // A refused free during the teardown is reported, but RM holds the golden image: the global buffers stay (has_globals()) for the next
  // channels, and the caller frees them with release_globals() at unload either way.
  return down;
}

bool nv_gsp_needs_scrubber_channel(const NvGspChip& chip, NvGspVersion version) {
  return version == NvGspVersion::R570 && (chip.chip_id == 0x162 || chip.chip_id == 0x164 || chip.chip_id == 0x166);
}

NvGspRmResult NvGspScrubberChannel::init(NvGspRmClient& client, NvGspFamily family, NvGspGrContext& gr, INvGspGpuMemory& memory, uint32_t chid,
                                         uint32_t method_buffer_bytes) {
  if (active_ || !gr.has_globals() || chid < nv_gsp_first_chid(client.rpc().version())) [[unlikely]] return fail(S::InvalidArgument);
  GrChannelSetup setup;
  setup.vaspace = kVaSpace;
  setup.channel = kChannel;
  setup.object = kObject;
  setup.chid = chid;
  setup.privileged = false;
  setup.method_buffer_bytes = method_buffer_bytes;
  setup.inst_bytes = align_up(0x2000 + uint64_t{method_buffer_bytes}, kGspPageBytes);
  GrChannelState state;
  NvGspRmResult result = bring_up(client, family, gr, memory, setup, &state);
  if (result.ok()) {
    namespace W = r570::NV2080_CTRL_INTERNAL_GR_INIT_BUG4208224_WAR_PARAMS;
    uint8_t params[W::kBytes] = {};   // bTeardown = 0
    result = client.control(client.subdevice(), static_cast<uint32_t>(r570::NV2080_CTRL_CMD_INTERNAL_KGR_INIT_BUG4208224_WAR), ByteView(params, sizeof(params)));
  }
  if (!result.ok()) [[unlikely]] {
    (void)tear_down(client, gr, memory, setup, &state);
    return result;
  }
  buffers_ = state.buffers;
  inst_address_ = state.inst;
  inst_bytes_ = setup.inst_bytes;
  active_ = true;
  return result;
}

NvGspRmResult NvGspScrubberChannel::fini(NvGspRmClient& client, NvGspGrContext& gr, INvGspGpuMemory& memory) {
  if (!active_) return NvGspRmResult{};
  namespace W = r570::NV2080_CTRL_INTERNAL_GR_INIT_BUG4208224_WAR_PARAMS;
  uint8_t params[W::kBytes] = {};
  put8(ByteView(params, sizeof(params)), W::kBTeardown, 1);
  NvGspRmResult first = client.control(client.subdevice(), static_cast<uint32_t>(r570::NV2080_CTRL_CMD_INTERNAL_KGR_INIT_BUG4208224_WAR), ByteView(params, sizeof(params)));
  GrChannelSetup setup;
  setup.vaspace = kVaSpace;
  setup.channel = kChannel;
  setup.object = kObject;
  setup.inst_bytes = inst_bytes_;
  GrChannelState state;
  state.inst = inst_address_;
  state.inst_allocated = state.vaspace_up = state.window_reserved = state.channel_up = state.object_up = true;
  state.buffers = buffers_;
  const NvGspRmResult down = tear_down(client, gr, memory, setup, &state);
  if (first.ok()) first = down;
  buffers_ = NvGspGrChannelBuffers{};
  active_ = false;
  return first;
}

// --- 11.2

uint32_t nv_gsp_gr_units(const NvGspStaticInfo& info) {
  const uint32_t gpcs = static_cast<uint32_t>(__builtin_popcount(info.gpc_mask));
  uint32_t tpcs = 0;
  for (uint32_t gpc = 0; gpc < kMaxGpcs; ++gpc) {
    if ((info.gpc_mask >> gpc & 1u) != 0) tpcs += static_cast<uint32_t>(__builtin_popcount(info.tpc_mask[gpc]));
  }
  return (tpcs << 8) | gpcs;
}

NvGspRmResult nv_gsp_get_zcull_info(NvGspRmClient& client, NvGspZcullInfo* out) {
  namespace Z = r570::NV2080_CTRL_GR_GET_ZCULL_INFO_PARAMS;
  if (client.rpc().version() != NvGspVersion::R570) return fail(S::NotInVersion);
  uint8_t params[Z::kBytes] = {};
  const NvGspRmResult result = client.control(client.subdevice(), static_cast<uint32_t>(r570::NV2080_CTRL_CMD_GR_GET_ZCULL_INFO), ByteView(params, sizeof(params)));
  if (!result.ok()) [[unlikely]] return result;
  const ConstByteView p(params, sizeof(params));
  out->width_align = get32(p, Z::kWidthAlignPixels);
  out->height_align = get32(p, Z::kHeightAlignPixels);
  out->pixel_squares_by_aliquots = get32(p, Z::kPixelSquaresByAliquots);
  out->aliquot_total = get32(p, Z::kAliquotTotal);
  out->region_byte_multiplier = get32(p, Z::kZcullRegionByteMultiplier);
  out->region_header_size = get32(p, Z::kZcullRegionHeaderSize);
  out->subregion_header_size = get32(p, Z::kZcullSubregionHeaderSize);
  out->subregion_count = get32(p, Z::kSubregionCount);
  out->subregion_width_align = get32(p, Z::kSubregionWidthAlignPixels);
  out->subregion_height_align = get32(p, Z::kSubregionHeightAlignPixels);
  return result;
}

}  // namespace hardware::nv_gsp
