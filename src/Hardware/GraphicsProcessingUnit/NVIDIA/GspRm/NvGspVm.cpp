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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspVm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"

namespace hardware::nv_gsp {

namespace {

using S = NvGspRpcStatus;

NvGspRmResult fail(S status) {
  NvGspRmResult result;
  result.status = status;
  return result;
}

// The levels[] entry of COPY_SERVER_RESERVED_PDES: 24 bytes each (144 / 6), fields in the order 9.1 lists them with natural alignment.
struct PdeLevelLayout {
  static constexpr uint32_t kBytes = 24, kPhysAddress = 0, kSize = 8, kAperture = 16, kPageShift = 20;
};
static_assert(PdeLevelLayout::kBytes * kMaxPdeLevels == 144);
constexpr uint32_t kPdeApertureVidmem = 1;   // 9.1: aperture = 1 (video memory) in this structure

// GMMU parameter layouts given inline by 9.6.
struct RegisterFaultBufferLayout {
  static constexpr uint32_t kHClient = 0x00, kHObject = 0x04, kSize = 0x08, kPtes = 0x10, kBytes = 0x810;
};
struct RegisterShadowLayout {
  static constexpr uint32_t kQueuePhysAddr = 0x00, kSize = 0x08, kMetadataSize = 0x0c, kPtes = 0x10, kType = 0x5dd0, kSharedMemory = 0x5dd8,
                            kBytes = 0x5de0;
};
static_assert(RegisterFaultBufferLayout::kPtes + kMaxReplayableFaultPages * 8 == RegisterFaultBufferLayout::kBytes);
static_assert(RegisterShadowLayout::kPtes + kMaxShadowFaultPages * 8 == RegisterShadowLayout::kType);

constexpr uint64_t kPteDescPages = 0x38;   // rpc_alloc_memory_v13_01: the page frame numbers follow the 8-byte PTE descriptor

}  // namespace

// --- 9.1

NvGspRmResult nv_gsp_alloc_vaspace(NvGspRmClient& client, uint32_t handle, bool externally_owned) {
  namespace V = r535::NV_VASPACE_ALLOCATION_PARAMETERS;
  uint8_t bytes[V::kBytes] = {};
  const ByteView p(bytes, sizeof(bytes));
  put32(p, V::kIndex, static_cast<uint32_t>(r535::NV_VASPACE_ALLOCATION_INDEX_GPU_NEW));
  put32(p, V::kFlags, externally_owned ? static_cast<uint32_t>(r535::NV_VASPACE_ALLOCATION_FLAGS_IS_EXTERNALLY_OWNED) : 0u);
  return client.alloc(client.device(), handle, static_cast<uint32_t>(r535::FERMI_VASPACE_A), ConstByteView(bytes, sizeof(bytes)));
}

NvGspRmResult nv_gsp_set_page_directory(NvGspRmClient& client, uint32_t vaspace, const NvGspPageDirectory& directory) {
  namespace D = r535::NV0080_CTRL_DMA_SET_PAGE_DIRECTORY_PARAMS;
  if (directory.entries == 0 || static_cast<uint32_t>(directory.aperture) > 2) [[unlikely]] return fail(S::InvalidArgument);
  uint8_t bytes[D::kBytes] = {};
  const ByteView p(bytes, sizeof(bytes));
  put64(p, D::kPhysAddress, directory.address);
  put32(p, D::kNumEntries, directory.entries);
  put32(p, D::kFlags, static_cast<uint32_t>(r535::NV0080_CTRL_DMA_SET_PAGE_DIRECTORY_FLAGS_APERTURE.place(static_cast<uint32_t>(directory.aperture))));
  put32(p, D::kHVASpace, vaspace);
  return client.control(client.device(), static_cast<uint32_t>(r535::NV0080_CTRL_CMD_DMA_SET_PAGE_DIRECTORY), p);
}

NvGspRmResult nv_gsp_unset_page_directory(NvGspRmClient& client, uint32_t vaspace) {
  namespace D = r535::NV0080_CTRL_DMA_UNSET_PAGE_DIRECTORY_PARAMS;
  uint8_t bytes[D::kBytes] = {};
  put32(ByteView(bytes, sizeof(bytes)), D::kHVASpace, vaspace);
  return client.control(client.device(), static_cast<uint32_t>(r535::NV0080_CTRL_CMD_DMA_UNSET_PAGE_DIRECTORY), ByteView(bytes, sizeof(bytes)));
}

NvGspRmResult nv_gsp_copy_server_reserved_pdes(NvGspRmClient& client, uint32_t vaspace, ArrayView<const NvGspPdeLevel> levels) {
  namespace C = r535::NV90F1_CTRL_VASPACE_COPY_SERVER_RESERVED_PDES_PARAMS;
  if (levels.empty() || levels.size() > kMaxPdeLevels) [[unlikely]] return fail(S::InvalidArgument);
  uint8_t bytes[C::kBytes] = {};
  const ByteView p(bytes, sizeof(bytes));
  put64(p, C::kPageSize, kRmManagedVaSize);
  put64(p, C::kVirtAddrLo, kRmManagedVaStart);
  put64(p, C::kVirtAddrHi, kRmManagedVaStart + kRmManagedVaSize - 1);   // inclusive (see the status file)
  put32(p, C::kNumLevelsToCopy, static_cast<uint32_t>(levels.size()));
  uint64_t at = C::kLevels;
  for (const NvGspPdeLevel& level : levels) {
    if (level.size == 0 || level.page_shift >= 64) [[unlikely]] return fail(S::InvalidArgument);
    put64(p, at + PdeLevelLayout::kPhysAddress, level.address);
    put64(p, at + PdeLevelLayout::kSize, level.size);
    put32(p, at + PdeLevelLayout::kAperture, kPdeApertureVidmem);
    put32(p, at + PdeLevelLayout::kPageShift, level.page_shift);
    at += PdeLevelLayout::kBytes;
  }
  return client.control(vaspace, static_cast<uint32_t>(r535::NV90F1_CTRL_CMD_VASPACE_COPY_SERVER_RESERVED_PDES), p);
}

// --- 9.2

NvGspRpcStatus nv_gsp_update_bar_pde(NvGspRpc& rpc, uint32_t bar_type, uint64_t entry_value, uint64_t level_shift) {
  namespace U = r535::UpdateBarPde_v15_00;
  if (bar_type > kBarTypeBar2 || level_shift >= 64) [[unlikely]] return S::InvalidArgument;
  uint8_t bytes[U::kBytes] = {};
  const ByteView p(bytes, sizeof(bytes));
  put32(p, U::kBarType, bar_type);
  put64(p, U::kEntryValue, entry_value);
  put64(p, U::kEntryLevelShift, level_shift);
  ByteBuffer reply(rpc.allocator());
  return rpc.call(Rpc::UpdateBarPde, ConstByteView(bytes, sizeof(bytes)), NvGspWait::Reply, &reply);
}

void nv_gsp_bar2_flush(driver::IRegisterSpace& window, uint64_t offset) {
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  (void)window.read32(offset);
}

// --- 9.4

bool nv_gsp_vram_layout(const NvGspStaticInfo& info, uint64_t non_wpr_heap_offset, NvGspVramLayout* out) {
  *out = NvGspVramLayout{};
  uint64_t total = 0, end = 0;
  bool any = false;
  for (uint32_t i = 0; i < info.region_count && i < kMaxFbRegions; ++i) {
    const NvGspFbRegion& region = info.regions[i];
    if (!region.usable()) continue;
    if (region.limit < region.base || region.limit == UINT64_MAX) [[unlikely]] return false;
    total += region.limit - region.base + 1;
    end = region.limit + 1 > end ? region.limit + 1 : end;
    any = true;
  }
  if (!any || end > non_wpr_heap_offset) [[unlikely]] return false;
  out->usable_bytes = total;
  out->usable_end = end;
  out->rm_reserved = non_wpr_heap_offset - end;
  return true;
}

// --- 9.5

uint32_t nv_gsp_sysmem_list_flags() {
  return static_cast<uint32_t>(r535::NVOS02_FLAGS_PHYSICALITY.place(static_cast<uint32_t>(r535::NVOS02_FLAGS_PHYSICALITY_NONCONTIGUOUS)) |
                               r535::NVOS02_FLAGS_LOCATION.place(static_cast<uint32_t>(r535::NVOS02_FLAGS_LOCATION_PCI)) |
                               r535::NVOS02_FLAGS_MAPPING.place(static_cast<uint32_t>(r535::NVOS02_FLAGS_MAPPING_NO_MAP)));
}

uint32_t nv_gsp_vidmem_list_flags() {
  return static_cast<uint32_t>(r535::NVOS02_FLAGS_PHYSICALITY.place(static_cast<uint32_t>(r535::NVOS02_FLAGS_PHYSICALITY_CONTIGUOUS)) |
                               r535::NVOS02_FLAGS_LOCATION.place(static_cast<uint32_t>(r535::NVOS02_FLAGS_LOCATION_VIDMEM)) |
                               r535::NVOS02_FLAGS_MAPPING.place(static_cast<uint32_t>(r535::NVOS02_FLAGS_MAPPING_NO_MAP)));
}

bool nv_gsp_contiguous_pages(uint64_t base, uint64_t bytes, List<uint64_t>* pages) {
  pages->clear();
  if (bytes == 0 || (base | bytes) % kGspPageBytes != 0 || bytes / kGspPageBytes > kMaxListPages || base > UINT64_MAX - bytes) [[unlikely]] {
    return false;
  }
  if (!pages->reserve(bytes / kGspPageBytes)) [[unlikely]] return false;
  for (uint64_t offset = 0; offset < bytes; offset += kGspPageBytes) (void)pages->push_back(base + offset);
  return true;
}

NvGspRpcStatus nv_gsp_alloc_memory(NvGspRpc& rpc, uint32_t client, uint32_t device, uint32_t handle, const NvGspMemoryList& list) {
  namespace A = r535::rpc_alloc_memory_v13_01;
  const uint64_t count = list.pages.size();
  if (count == 0 || count > kMaxListPages || list.length != count * kGspPageBytes) [[unlikely]] return S::InvalidArgument;
  ByteBuffer request(rpc.allocator());
  if (!request.put_zeros(kPteDescPages + count * 8)) [[unlikely]] return S::OutOfMemory;
  const ByteView p = request.writable_view();
  put32(p, A::kHClient, client);
  put32(p, A::kHDevice, device);
  put32(p, A::kHMemory, handle);
  put32(p, A::kHClass, list.class_id);
  put32(p, A::kFlags, list.flags);
  put32(p, A::kPteAdjust, 0);
  put32(p, A::kFormat, list.format);
  put64(p, A::kLength, list.length);
  put32(p, A::kPageCount, static_cast<uint32_t>(count));
  // The PTE descriptor: idr bits 1:0 = 0, reserved bits 15:2, length bits 31:16 = the page count.
  put32(p, A::kPteDesc, static_cast<uint32_t>(count) << 16);
  uint64_t at = kPteDescPages;
  for (const uint64_t page : list.pages) {
    if (page % kGspPageBytes != 0) [[unlikely]] return S::InvalidArgument;
    put64(p, at, page >> 12);
    at += 8;
  }
  ByteBuffer reply(rpc.allocator());
  return rpc.call(Rpc::AllocMemory, request.view(), NvGspWait::PollReply, &reply);
}

// --- 9.6

NvGspRmResult nv_gsp_gmmu_static_info(NvGspRpc& rpc, uint32_t client, uint32_t subdevice, NvGspGmmuStaticInfo* out) {
  uint8_t bytes[16] = {};
  const NvGspRmResult result = nv_gsp_rm_control(rpc, client, subdevice, kCtrlGmmuGetStaticInfo, ByteView(bytes, sizeof(bytes)));
  if (!result.ok()) [[unlikely]] return result;
  const ConstByteView p(bytes, sizeof(bytes));
  out->replayable_size = get32(p, 0);
  out->replayable_metadata_size = get32(p, 4);
  out->non_replayable_size = get32(p, 8);
  out->non_replayable_metadata_size = get32(p, 12);
  return result;
}

NvGspRmResult NvGspReplayableFaultBuffer::setup(NvGspRpc& rpc, NvGspInternal internal, uint32_t bytes, uint32_t owner_client, uint32_t owner_object) {
  using R = RegisterFaultBufferLayout;
  if (registered_ || bytes == 0 || align_up(bytes, kGspPageBytes) / kGspPageBytes > kMaxReplayableFaultPages) [[unlikely]] return fail(S::InvalidArgument);
  if (!memory_.allocate(bytes)) [[unlikely]] return fail(S::OutOfMemory);
  ByteBuffer params(rpc.allocator());
  if (!params.put_zeros(R::kBytes)) [[unlikely]] {
    memory_.release();
    return fail(S::OutOfMemory);
  }
  const ByteView p = params.writable_view();
  put32(p, R::kHClient, owner_client);
  put32(p, R::kHObject, owner_object);
  put32(p, R::kSize, bytes);
  for (uint64_t page = 0; page < memory_.page_count(); ++page) put64(p, R::kPtes + page * 8, memory_.page_address(page));
  memory_.clean();
  const NvGspRmResult result = nv_gsp_rm_control(rpc, internal.client, internal.subdevice, kCtrlGmmuRegisterFaultBuffer, p);
  if (!result.ok()) [[unlikely]] {
    memory_.release();
    return result;
  }
  registered_ = true;
  return result;
}

NvGspRmResult NvGspReplayableFaultBuffer::teardown(NvGspRpc& rpc, NvGspInternal internal) {
  if (!registered_) return NvGspRmResult{};
  const NvGspRmResult result = nv_gsp_rm_control(rpc, internal.client, internal.subdevice, kCtrlGmmuUnregisterFaultBuffer, ByteView());
  if (!result.ok()) [[unlikely]] return result;   // the memory stays: the hardware may still write to it
  registered_ = false;
  memory_.release();
  return result;
}

NvGspRmResult NvGspShadowFaultQueue::setup(NvGspRpc& rpc, NvGspInternal internal, uint32_t bytes, uint32_t metadata_bytes, uint32_t type) {
  using R = RegisterShadowLayout;
  if (registered_ || bytes < 2 * kFaultPacketBytes || type > kShadowTypeReplayable || metadata_bytes > UINT32_MAX - bytes) [[unlikely]] {
    return fail(S::InvalidArgument);
  }
  const uint64_t total = uint64_t{bytes} + metadata_bytes;
  if (align_up(total, kGspPageBytes) / kGspPageBytes > kMaxShadowFaultPages) [[unlikely]] return fail(S::InvalidArgument);
  if (!memory_.allocate(total)) [[unlikely]] return fail(S::OutOfMemory);
  if (!header_.allocate(allocator_, kGspPageBytes)) [[unlikely]] {
    memory_.release();
    return fail(S::OutOfMemory);
  }
  // 9.6 step 2: the header.
  capacity_ = bytes / kFaultPacketBytes;
  const ByteView h = header_.view();
  put64(h, Header::kCapacity, capacity_);
  put64(h, Header::kAllocator, 0);
  put64(h, Header::kData, 0);
  put64(h, Header::kMsgSize, kFaultPacketBytes);
  put64(h, Header::kGet, 0);
  put64(h, Header::kPut, 0);
  header_.clean();
  memory_.clean();
  // Step 3: registration.
  ByteBuffer params(rpc.allocator());
  if (!params.put_zeros(R::kBytes)) [[unlikely]] {
    header_.release();
    memory_.release();
    return fail(S::OutOfMemory);
  }
  const ByteView p = params.writable_view();
  put64(p, R::kQueuePhysAddr, header_.bus());
  put32(p, R::kSize, bytes);
  put32(p, R::kMetadataSize, metadata_bytes);
  for (uint64_t page = 0; page < memory_.page_count(); ++page) put64(p, R::kPtes + page * 8, memory_.page_address(page));
  put32(p, R::kType, type);
  put64(p, R::kSharedMemory, 0);
  const NvGspRmResult result = nv_gsp_rm_control(rpc, internal.client, internal.subdevice, kCtrlGmmuRegisterShadowFaultBuffer, p);
  if (!result.ok()) [[unlikely]] {
    header_.release();
    memory_.release();
    return result;
  }
  type_ = type;
  registered_ = true;
  drained_ = 0;
  return result;
}

NvGspRmResult NvGspShadowFaultQueue::teardown(NvGspRpc& rpc, NvGspInternal internal) {
  if (!registered_) return NvGspRmResult{};
  uint8_t bytes[4] = {};
  put32(ByteView(bytes, sizeof(bytes)), 0, type_);
  const NvGspRmResult result = nv_gsp_rm_control(rpc, internal.client, internal.subdevice, kCtrlGmmuUnregisterShadowFaultBuffer, ByteView(bytes, sizeof(bytes)));
  if (!result.ok()) [[unlikely]] return result;   // GSP-RM may still write: keep the memory
  registered_ = false;
  header_.release();
  memory_.release();
  return result;
}

NvGspShadowFaultQueue::Drain NvGspShadowFaultQueue::next_packet(uint64_t* get, ByteView packet) {
  header_.invalidate();
  const ByteView h = header_.view();
  const uint64_t put = shared_load64(h, Header::kPut);   // GSP-RM's line
  const uint64_t current = shared_load64(h, Header::kGet);
  if (put >= capacity_ || current >= capacity_) [[unlikely]] return Drain::Corrupt;
  if (put == current) return Drain::NotRegistered;
  memory_.invalidate();
  if (!memory_.read(current * kFaultPacketBytes, packet)) [[unlikely]] return Drain::Corrupt;
  *get = current;
  return Drain::Ok;
}

void NvGspShadowFaultQueue::advance(uint64_t get) {
  // The packet was copied before getIdx moves (9.6 step 4: a read barrier, then the write).
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  const uint64_t next = get + 1 == capacity_ ? 0 : get + 1;
  shared_store64(header_.view(), Header::kGet, next);
  header_.clean();
  ++drained_;
}

}  // namespace hardware::nv_gsp
