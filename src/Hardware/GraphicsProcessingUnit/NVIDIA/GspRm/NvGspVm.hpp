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

// Memory management through GSP-RM (docs/Hardware/Nvidia/GspRm.md section 9): who owns which page tables, told to RM.
//
//   - 9.1 VA-space objects: host-owned page tables (IS_EXTERNALLY_OWNED, SET_PAGE_DIRECTORY / UNSET_PAGE_DIRECTORY) and RM-shared ones
//     (COPY_SERVER_RESERVED_PDES for RM's 512 MiB window at 4 GiB).
//   - 9.2 BAR2: UPDATE_BAR_PDE set and clear, and the posted-write flush; 9.3 BAR1 is RM's directory (`bar1_pde_base` of the static info).
//   - 9.4 usable VRAM and the RM-reserved size from the static info's FB regions and the WPR2 layout.
//   - 9.5 ALLOC_MEMORY page lists (system memory and VRAM).
//   - 9.6 MMU fault buffers: the replayable buffer RM programs, and the shadow non-replayable queue GSP-RM fills, drained on MMU_FAULT_QUEUED.
//
// The page tables themselves (their format, the BAR2 tables, the reserved window in the host's tables) belong to the family unit
// (MemoryAndFifo.md); these functions take their addresses.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPostInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRadix3.hpp"

namespace hardware::nv_gsp {

// --- 9.1

enum class NvGspAperture : uint8_t { Vidmem = 0, SysmemCoherent = 1, SysmemNoncoherent = 2 };

inline constexpr uint64_t kRmManagedVaStart = 0x100000000ull;   // SPLIT_VAS_SERVER_RM_MANAGED_VA_START
inline constexpr uint64_t kRmManagedVaSize = 0x20000000ull;     // 512 MiB
inline constexpr uint32_t kRmManagedPageShift = 29;             // the host reserves the window at the 512 MiB page size
inline constexpr uint32_t kMaxPdeLevels = 6;                    // GMMU_FMT_MAX_LEVELS

// FERMI_VASPACE_A under the client's device: index GPU_NEW, IS_EXTERNALLY_OWNED when the host owns the page tables.
[[nodiscard]] NvGspRmResult nv_gsp_alloc_vaspace(NvGspRmClient& client, uint32_t handle, bool externally_owned);

struct NvGspPageDirectory {
  uint64_t address = 0;    // the host's top-level page directory
  uint32_t entries = 0;    // entries of the top level
  NvGspAperture aperture = NvGspAperture::Vidmem;
};
// NV0080_CTRL_CMD_DMA_SET_PAGE_DIRECTORY on the device for an externally owned VA space.
[[nodiscard]] NvGspRmResult nv_gsp_set_page_directory(NvGspRmClient& client, uint32_t vaspace, const NvGspPageDirectory& directory);
// NV0080_CTRL_CMD_DMA_UNSET_PAGE_DIRECTORY, before the VA space is freed.
[[nodiscard]] NvGspRmResult nv_gsp_unset_page_directory(NvGspRmClient& client, uint32_t vaspace);

// One level of the host's tables over RM's window, from the top.
struct NvGspPdeLevel {
  uint64_t address = 0;    // physical address of the level's first table (video memory)
  uint64_t size = 0;       // entries x entry size
  uint32_t page_shift = 0; // the VA shift of one entry of this level
};
// NV90F1_CTRL_CMD_VASPACE_COPY_SERVER_RESERVED_PDES on an RM-shared VA space: 1 to 6 levels.
[[nodiscard]] NvGspRmResult nv_gsp_copy_server_reserved_pdes(NvGspRmClient& client, uint32_t vaspace, ArrayView<const NvGspPdeLevel> levels);

// --- 9.2, 9.3

inline constexpr uint32_t kBarTypeBar1 = 0;
inline constexpr uint32_t kBarTypeBar2 = 1;
inline constexpr uint64_t kBar2RootLevelShift = 47;   // the Turing-and-later 5-level layout: PD3 entries cover 2^47 bytes

// UPDATE_BAR_PDE (70) with UpdateBarPde_v15_00, waiting for the reply: `entry_value` is the host's BAR2 root entry 0, or 0 on teardown.
[[nodiscard]] NvGspRpcStatus nv_gsp_update_bar_pde(NvGspRpc& rpc, uint32_t bar_type, uint64_t entry_value, uint64_t level_shift = kBar2RootLevelShift);
// Flushes posted BAR2 writes: a full barrier, then a read back through `window` (a write-combined mapping of BAR2, or of the raw aperture
// before BAR2 is up) at `offset`.
void nv_gsp_bar2_flush(driver::IRegisterSpace& window, uint64_t offset = 0);

// --- 9.4

struct NvGspVramLayout {
  uint64_t usable_bytes = 0;   // sum of the usable regions
  uint64_t usable_end = 0;     // one past the end of the highest usable region
  uint64_t rm_reserved = 0;    // usable_end up to the non-WPR heap: RM's, preserved on suspend (15.2)
};
// False when no region is usable or a usable region reaches past the non-WPR heap.
[[nodiscard]] bool nv_gsp_vram_layout(const NvGspStaticInfo& info, uint64_t non_wpr_heap_offset, NvGspVramLayout* out);

// --- 9.5

inline constexpr uint32_t kMemoryListSystem = 0x81;   // NV01_MEMORY_LIST_SYSTEM
inline constexpr uint32_t kMemoryListFbmem = 0x82;    // NV01_MEMORY_LIST_FBMEM
inline constexpr uint32_t kVramListFormat = 6;        // NV_MMU_PTE_KIND_GENERIC_MEMORY
inline constexpr uint32_t kMaxListPages = 0xffff;     // the PTE descriptor's 16-bit length

struct NvGspMemoryList {
  uint32_t class_id = kMemoryListSystem;
  uint32_t flags = 0;        // NVOS02 flags
  uint32_t format = 0;
  uint64_t length = 0;       // bytes
  ArrayView<const uint64_t> pages;   // the address of each 4 KiB page, in order
};
// NVOS02 flags of a scattered system-memory list (noncontiguous, PCI, no map) and of a VRAM list (contiguous, VIDMEM, no map).
[[nodiscard]] uint32_t nv_gsp_sysmem_list_flags();
[[nodiscard]] uint32_t nv_gsp_vidmem_list_flags();
// The list of a contiguous range (VRAM regions): `bytes` / 4 KiB pages from `base`. False when misaligned, empty or too long.
[[nodiscard]] bool nv_gsp_contiguous_pages(uint64_t base, uint64_t bytes, List<uint64_t>* pages);
// ALLOC_MEMORY (4) creating `handle` under `device` of `client`, sent with the poll-for-reply policy (15.2). InvalidArgument for an empty
// list, unaligned or mismatched pages (length != pages x 4 KiB) or more than kMaxListPages pages.
[[nodiscard]] NvGspRpcStatus nv_gsp_alloc_memory(NvGspRpc& rpc, uint32_t client, uint32_t device, uint32_t handle, const NvGspMemoryList& list);

// --- 9.6

inline constexpr uint32_t kCtrlGmmuGetStaticInfo = 0x20800a59;
inline constexpr uint32_t kCtrlGmmuRegisterFaultBuffer = 0x20800a9b;
inline constexpr uint32_t kCtrlGmmuUnregisterFaultBuffer = 0x20800a9c;
inline constexpr uint32_t kCtrlGmmuRegisterShadowFaultBuffer = 0x20800a9d;
inline constexpr uint32_t kCtrlGmmuUnregisterShadowFaultBuffer = 0x20800a9e;
inline constexpr uint32_t kFaultPacketBytes = 32;              // NVC369_BUF_SIZE
inline constexpr uint32_t kMaxReplayableFaultPages = 256;
inline constexpr uint32_t kMaxShadowFaultPages = 3000;
inline constexpr uint32_t kShadowTypeNonReplayable = 0;
inline constexpr uint32_t kShadowTypeReplayable = 1;

struct NvGspGmmuStaticInfo {
  uint32_t replayable_size = 0, replayable_metadata_size = 0, non_replayable_size = 0, non_replayable_metadata_size = 0;
};
// NV2080_CTRL_CMD_INTERNAL_GMMU_GET_STATIC_INFO on the internal subdevice.
[[nodiscard]] NvGspRmResult nv_gsp_gmmu_static_info(NvGspRpc& rpc, uint32_t client, uint32_t subdevice, NvGspGmmuStaticInfo* out);

// Where the internal controls go: RM's internal client and subdevice (7.5 static info).
struct NvGspInternal {
  uint32_t client = 0, subdevice = 0;
};

// The replayable fault buffer: host memory that RM programs into the hardware; the host then reads PUT and writes GET in the fault-buffer
// registers itself (TuringAndLater.md 5.2).
class NvGspReplayableFaultBuffer {
 public:
  explicit NvGspReplayableFaultBuffer(allocators::IAllocator& allocator) : memory_(allocator) {}
  // Allocates `bytes` (page-granular, at most 256 pages) and registers it with `owner_client`/`owner_object` (0 is allowed, 9.6).
  [[nodiscard]] NvGspRmResult setup(NvGspRpc& rpc, NvGspInternal internal, uint32_t bytes, uint32_t owner_client, uint32_t owner_object);
  // Unregisters it, then frees the memory. When RM refuses, the memory stays allocated (RM may still have the hardware writing to it).
  [[nodiscard]] NvGspRmResult teardown(NvGspRpc& rpc, NvGspInternal internal);
  bool registered() const { return registered_; }
  const NvGspPagedMemory& memory() const { return memory_; }

 private:
  NvGspPagedMemory memory_;
  bool registered_ = false;
};

// The shadow non-replayable fault queue: a ring of 32-byte packets that GSP-RM copies faults into, with a header page that holds
// capacity, msgSize, getIdx (host, its own line) and putIdx (GSP-RM, its own line).
class NvGspShadowFaultQueue {
 public:
  struct Header {   // offsets in the header page (9.6 step 2)
    static constexpr uint64_t kCapacity = 0x00, kAllocator = 0x08, kData = 0x10, kMsgSize = 0x18, kGet = 0x40, kPut = 0x80;
  };
  enum class Drain : uint8_t { Ok, NotRegistered, Corrupt };

  explicit NvGspShadowFaultQueue(allocators::IAllocator& allocator) : allocator_(allocator), memory_(allocator) {}
  // Allocates the buffer (`bytes` + `metadata_bytes`, at most 3000 pages) and the header page, initialises the header and registers both.
  [[nodiscard]] NvGspRmResult setup(NvGspRpc& rpc, NvGspInternal internal, uint32_t bytes, uint32_t metadata_bytes, uint32_t type = kShadowTypeNonReplayable);
  [[nodiscard]] NvGspRmResult teardown(NvGspRpc& rpc, NvGspInternal internal);
  bool registered() const { return registered_; }
  uint64_t capacity() const { return capacity_; }
  uint64_t header_address() const { return header_.bus(); }
  const NvGspPagedMemory& memory() const { return memory_; }

  // On MMU_FAULT_QUEUED: hands every queued packet to `sink` (a callable taking ConstByteView of 32 bytes) in order and advances getIdx after
  // each. Corrupt when GSP-RM's putIdx is out of range (nothing is consumed then).
  template <class Sink>
  [[nodiscard]] Drain drain(Sink&& sink) {
    if (!registered_) [[unlikely]] return Drain::NotRegistered;
    uint8_t packet[kFaultPacketBytes];
    for (;;) {
      uint64_t get = 0;
      const Drain next = next_packet(&get, ByteView(packet, sizeof(packet)));
      if (next == Drain::NotRegistered) return Drain::Ok;   // (empty)
      if (next != Drain::Ok) [[unlikely]] return next;
      sink(ConstByteView(packet, sizeof(packet)));
      advance(get);
    }
  }
  uint64_t drained() const { return drained_; }

 private:
  // Copies the packet at getIdx; NotRegistered here means "empty".
  Drain next_packet(uint64_t* get, ByteView packet);
  void advance(uint64_t get);

  allocators::IAllocator& allocator_;
  NvGspPagedMemory memory_;
  driver::DmaBuffer header_;
  uint64_t capacity_ = 0;
  uint32_t type_ = kShadowTypeNonReplayable;
  bool registered_ = false;
  uint64_t drained_ = 0;
};

}  // namespace hardware::nv_gsp
