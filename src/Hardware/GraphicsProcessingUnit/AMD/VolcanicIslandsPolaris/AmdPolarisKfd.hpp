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
// User-mode compute queues of GFX8 (docs/Hardware/AMD/VolcanicIslandsPolaris.Kfd.md): which chips take part (section 1), the HIQ
// packets (2), the user-queue MQD (3) with the context-save sizing (3.1), the process apertures, VMID programming and PASID binding (4),
// the SDMA user queues (5), the direct HQD load, dump and removal (6), and AmdPolarisKfdScheduler, the hardware-scheduling mode: the
// HIQ mapped through the KIQ, SET_RESOURCES, processes and queues, the run list (MAP_PROCESS and MAP_QUEUES in a GART IB) sent with
// RUN_LIST, preemption with UNMAP_QUEUES, each step fenced with QUERY_STATUS.
//
// Section 7 (the CWSR trap handler) is a shader program the scheduler maps for user processes; the unit does not supply one, so CWSR is
// offered only when the caller gives a handler (TBA / TMA) and a save area of the 3.1 size (status file, open gaps).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGartBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

// ------------------------------------------------------------------------------------------------------------------- 1

inline constexpr uint32_t kKfdFirstVmid = 8, kKfdVmidCount = 8, kKfdVmidMask = 0xFF00;
inline constexpr uint32_t kKfdSdmaQueuesPerEngine = 2;
inline constexpr uint32_t kKfdProcessQuantum = 10;
inline constexpr uint32_t kKfdDoorbellBytes = 4, kKfdIhEntryBytes = 16;

struct KfdSupport {
  bool supported = false;          // a compute scheduler runs on this chip (Topaz and Stoney: no)
  uint32_t target_version = 0;     // gfx_target_version: 80001 Carrizo, 80002 Tonga, 80003 the others
  bool cwsr = false;               // context save / restore (all but Tonga)
  bool needs_pcie_atomics = false; // discrete parts outside a virtual function
  uint32_t eop_bytes = 0;          // per queue: 0x8000 on Tonga, 4096 elsewhere
};
// Under SR-IOV only Fiji and Polaris 10 take part.
KfdSupport kfd_support(const ChipInfo& info, bool virtual_function);

// ------------------------------------------------------------------------------------------------------------------- 2

enum class KfdSchedulerQueue : uint8_t { Kiq = 0, Hiq = 1, Diq = 4 };
struct KfdSetResources {
  KfdSchedulerQueue queue_type = KfdSchedulerQueue::Hiq;
  uint32_t vmid_mask = kKfdVmidMask;    // 16 bits
  uint32_t unmap_latency = 0;           // 100 ms units, 8 bits
  uint64_t queue_mask = 0;
  uint64_t gws_mask = 0;
  uint32_t oac_mask = 0;                // 16 bits
  uint32_t gds_heap_base = 0, gds_heap_size = 0;   // 6 bits each
};
[[nodiscard]] bool pm4_kfd_set_resources(AmdPolarisCommandWriter& writer, const KfdSetResources& resources);

inline constexpr uint32_t kRunListMaxProcesses = 15;   // the 4-bit process count
struct KfdRunList {
  uint64_t ib_address = 0;   // dword aligned, 48 bits
  uint32_t ib_dwords = 0;    // 20 bits
  bool chain = false, offload_polling = false;
  uint32_t process_count = 0;
};
[[nodiscard]] bool pm4_run_list(AmdPolarisCommandWriter& writer, const KfdRunList& list);

struct KfdMapProcess {
  uint32_t pasid = 0;
  bool debug_queue = false;
  uint32_t quantum = kKfdProcessQuantum;   // 7 bits
  uint64_t page_directory = 0;             // 4 KiB aligned, 40 bits (written >> 12)
  uint32_t sh_mem_bases = 0, sh_mem_config = 0, ape1_base = 1, ape1_limit = 0;
  uint32_t hidden_private_base = 0;        // SH_HIDDEN_PRIVATE_BASE_VMID: the scratch backing address
  uint64_t gds_address = 0;
  uint32_t gws_entries = 0, oac_entries = 0, gds_size = 0;
  uint32_t queue_count = 0;                // 10 bits
  uint64_t completion_signal = 0;
};
[[nodiscard]] bool pm4_map_process(AmdPolarisCommandWriter& writer, const KfdMapProcess& process);

enum class KfdQueueType : uint8_t { Normal = 0, Debug = 1, StaticNormal = 2, StaticLowLatency = 3 };
enum class KfdEngine : uint8_t { Compute = 0, Sdma0 = 2, Sdma1 = 3 };
struct KfdMapQueue {
  KfdQueueType type = KfdQueueType::Normal;
  KfdEngine engine = KfdEngine::Compute;
  bool firmware_chooses = true;   // queue select 1; false: the slot below (queue select 0)
  CpQueueId slot;
  bool check_disable = false;
  uint32_t doorbell = 0;          // dword index into the doorbell BAR (21 bits)
  uint64_t mqd_address = 0, wptr_address = 0;
};
[[nodiscard]] bool pm4_kfd_map_queues(AmdPolarisCommandWriter& writer, const KfdMapQueue& queue);

enum class KfdUnmapSelect : uint8_t { Doorbells = 0, Pasid = 1, All = 2, AllNonStatic = 3 };
struct KfdUnmap {
  Pm4UnmapAction action = Pm4UnmapAction::Preempt;
  KfdUnmapSelect select = KfdUnmapSelect::All;
  KfdEngine engine = KfdEngine::Compute;
  uint32_t pasid = 0;
  uint32_t doorbells[4] = {};
  uint32_t doorbell_count = 0;   // 1..4 with Doorbells
};
[[nodiscard]] bool pm4_kfd_unmap_queues(AmdPolarisCommandWriter& writer, const KfdUnmap& unmap);

// ------------------------------------------------------------------------------------------------------------------- 3

struct KfdQueueParams {
  uint32_t doorbell = 0;
  uint64_t ring_address = 0, ring_bytes = 0;     // 256-byte aligned; power of two, 1 KiB .. 2^31 bytes (QUEUE_SIZE is 6 bits)
  uint64_t rptr_address = 0, wptr_address = 0;   // the user's read- and write-pointer addresses
  uint64_t eop_address = 0, eop_bytes = 0;       // 256-byte aligned; at least 32 bytes
  uint64_t mqd_address = 0;                      // 256-byte aligned (the dynamic CU mask follows the MQD there)
  uint32_t vmid = 0;
  uint32_t priority = 7;                         // 0..15
  ArrayView<const uint32_t> cu_mask;             // empty: all CUs; else bit i = CU i of the chip, in SE order
  bool aql = false;
  bool hiq = false;
  bool perfcount = false;
  uint64_t tba = 0, tma = 0;                     // trap handler and its memory (0: none); 256-byte aligned
  uint64_t ctx_save_address = 0, ctx_save_bytes = 0, control_stack_bytes = 0;   // CWSR (0: off)
};
// 0 to 6 low (0), 7 to 10 medium (1), 11 to 15 high (2).
uint32_t kfd_pipe_priority(uint32_t priority);
// Section 3's EOP_SIZE: min(0xA, log2(bytes / 8)).
uint32_t kfd_eop_size(uint64_t eop_bytes);
// COMPUTE_STATIC_THREAD_MGMT_SE0..3 for a user CU mask: bit i of the mask is CU (i % cus_per_se) of SE (i / cus_per_se); an empty
// mask enables everything. False for a mask that enables no CU of the chip.
[[nodiscard]] bool kfd_spread_cu_mask(const GfxConfig& config, ArrayView<const uint32_t> mask, uint32_t out[4]);
// The vi_mqd of section 3 (built from zero: the scheduler's queues are not taken from an HQD). False and nothing written for a bad
// parameter (alignment, ring size, doorbell, VMID, priority, a CWSR or trap request on a chip without CWSR, an empty CU mask).
[[nodiscard]] bool kfd_mqd_init(const ChipInfo& info, const GfxConfig& config, const KfdQueueParams& params, ArrayView<uint32_t> mqd);

struct CwsrSizes {
  uint32_t waves = 0;
  uint64_t control_stack = 0, workgroup_data = 0, save_area = 0, debugger = 0;
};
inline constexpr uint64_t kCwsrVgprBytes = 0x40000, kCwsrSgprBytes = 0x4000, kCwsrLdsBytes = 0x10000, kCwsrHwregBytes = 0x1000;
// 3.1 for `cus` CUs, `arrays` shader arrays in all, `arrays_per_engine` per SE; `debug` adds the debugger area.
CwsrSizes cwsr_sizes(uint32_t cus, uint32_t arrays, uint32_t arrays_per_engine, bool debug);

// ------------------------------------------------------------------------------------------------------------------- 4

inline constexpr uint64_t kKfdLdsApertureBase = uint64_t{1} << 61, kKfdApertureBytes = uint64_t{1} << 32;
inline constexpr uint64_t kKfdScratchApertureBase = kKfdLdsApertureBase + kKfdApertureBytes;
inline constexpr uint64_t kApe1FixedMask = 0xFFFF80000000FFFFull;
inline constexpr uint32_t kApe1DisabledBase = 1, kApe1DisabledLimit = 0;
uint32_t kfd_aperture_nybble();   // (LDS base >> 60) & 0xE
uint32_t kfd_sh_mem_bases();
uint32_t kfd_sh_mem_config(bool coherent);
// The APE1 window [address, address + bytes): false when the bits of kApe1FixedMask are not as required (base 0, limit 0xFFFF).
[[nodiscard]] bool kfd_ape1(uint64_t address, uint64_t bytes, uint32_t* base, uint32_t* limit);
// SDMA user-queue VIRTUAL_ADDR: the nybble at SHARED_BASE.
uint32_t kfd_sdma_virtual_addr();

struct KfdVmidState {
  uint32_t sh_mem_config = 0, sh_mem_bases = 0, ape1_base = kApe1DisabledBase, ape1_limit = kApe1DisabledLimit;
};
// The per-VMID registers through SRBM_GFX_CNTL (VMID 8..15), and the page directory (VM_CONTEXT8_PAGE_TABLE_BASE_ADDR + vmid - 8).
[[nodiscard]] bool kfd_program_vmid(AmdPolarisAccess& access, uint32_t vmid, const KfdVmidState& state);
[[nodiscard]] bool kfd_set_page_directory(AmdPolarisAccess& access, uint32_t vmid, uint64_t directory);
// PASID binding steps 1 to 3 (pasid 0: unbind). False on a bad VMID or PASID, or when the update status never showed the VMID's bit.
inline constexpr uint32_t kAtcVmidPasidMappingUpdateStatus = 0x3398 / 4;   // SouthernSeaIslands.Registers.md (same GMC ATC block)
[[nodiscard]] bool kfd_bind_pasid(AmdPolarisAccess& access, uint32_t vmid, uint32_t pasid);
// CPC_INT_CNTL TIME_STAMP_INT_ENABLE and OPCODE_ERROR_INT_ENABLE of one pipe (selected through SRBM_GFX_CNTL).
void kfd_pipe_interrupts(AmdPolarisAccess& access, uint32_t me, uint32_t pipe, bool enable);

// ------------------------------------------------------------------------------------------------------------------- 5

enum class KfdStatus : uint8_t { Done, BadArgument, Timeout, NotRunning, OutOfMemory, NoQueue, Busy, SubmitFailed, Unsupported };
const char* kfd_status_name(KfdStatus status);

inline constexpr uint32_t kSdmaRlcEngineStride = 0x200, kSdmaRlcQueueStride = 0x80;
inline constexpr uint64_t kSdmaRlcIdleTimeoutUs = 2'000'000, kSdmaRlcIdlePollUs = 500;
// The register `rlc0_index` (an SDMA0_RLC0_* index) of engine 0..1, queue 0..1.
inline constexpr uint32_t kfd_sdma_register(uint32_t engine, uint32_t queue, uint32_t rlc0_index) {
  return rlc0_index + engine * kSdmaRlcEngineStride + queue * kSdmaRlcQueueStride;
}
struct KfdSdmaQueueParams {
  uint32_t engine = 0, queue = 0;
  uint64_t ring_address = 0, ring_bytes = 0;   // 256-byte aligned, power of two, 1 KiB .. 2^33 bytes
  uint64_t rptr_address = 0;                   // 4-byte aligned
  uint32_t doorbell = 0, vmid = 0;
};
// vi_sdma_mqd (128 dwords).
[[nodiscard]] bool kfd_sdma_mqd_init(const KfdSdmaQueueParams& params, ArrayView<uint32_t> mqd);
// Loading steps 1 to 5. `user_wptr`: the user's write pointer, or null. Timeout when the queue never went idle (nothing else written).
[[nodiscard]] KfdStatus kfd_sdma_load(AmdPolarisAccess& access, ArrayView<const uint32_t> mqd, const uint32_t* user_wptr);
// Destroying: RB_ENABLE off, the idle wait, the doorbell off; the read pointer saved into the MQD.
[[nodiscard]] KfdStatus kfd_sdma_destroy(AmdPolarisAccess& access, ArrayView<uint32_t> mqd);
bool kfd_sdma_occupied(AmdPolarisAccess& access, uint32_t engine, uint32_t queue);

// ------------------------------------------------------------------------------------------------------------------- 6

inline constexpr uint32_t kHqdDumpRegisters = 58;
inline constexpr uint32_t kIqTimerPolls = 5000, kIqReqPendPolls = 1000;
// Load steps 1 to 7 with the queue selected. `user_wptr`: null when none; `aql`: the write pointer counts 64-byte packets.
[[nodiscard]] KfdStatus kfd_hqd_load(AmdPolarisAccess& access, const CpQueueId& id, ArrayView<const uint32_t> mqd, const uint32_t* user_wptr,
                                     bool aql, bool hiq);
// Removal steps 1 to 4: `request` 0 none, 1 drain, 2 reset waves; `timeout_ms` for the ACTIVE poll.
[[nodiscard]] KfdStatus kfd_hqd_destroy(AmdPolarisAccess& access, const CpQueueId& id, uint32_t request, uint32_t timeout_ms, bool hiq);
// Occupied: ACTIVE set and CP_HQD_PQ_BASE / _HI equal to the ring address >> 8.
bool kfd_hqd_occupied(AmdPolarisAccess& access, const CpQueueId& id, uint64_t ring_address);
// The 58 registers (COMPUTE_STATIC_THREAD_MGMT_SE0..3, CP_MQD_BASE_ADDR .. CP_HQD_EOP_DONES): out[i] = {register, value}.
struct HqdRegister {
  uint32_t index = 0, value = 0;
};
[[nodiscard]] bool kfd_hqd_dump(AmdPolarisAccess& access, const CpQueueId& id, ArrayView<HqdRegister> out);
// RLC_CP_SCHEDULERS scheduler 1 (bits 15:8) for the HIQ: (me << 5) | (pipe << 3) | queue | 0x80.
uint32_t hiq_scheduler_value(uint32_t current, const CpQueueId& hiq);

// ------------------------------------------------------------------------------------------------------------------- HWS

inline constexpr uint32_t kKfdMaxProcesses = kRunListMaxProcesses, kKfdMaxQueues = 64;
inline constexpr uint32_t kMapProcessDwords = 16, kMapQueuesDwords = 7, kUnmapQueuesDwords = 6, kRunListDwords = 4;
// The longest run list: every process with its MAP_PROCESS and every queue with its MAP_QUEUES.
inline constexpr uint32_t kKfdRunListDwords = kKfdMaxProcesses * kMapProcessDwords + kKfdMaxQueues * kMapQueuesDwords;
inline constexpr uint64_t kKfdControlRunList = 4096;   // the run-list IB's offset in the control block (the fence is at 0)
inline constexpr uint32_t kKfdUnmapLatency = 20;   // 2 s, in 100 ms units

struct KfdProcess {
  uint32_t pasid = 0;
  uint64_t page_directory = 0;
  bool coherent = true;
  uint32_t ape1_base = kApe1DisabledBase, ape1_limit = kApe1DisabledLimit;
  uint32_t hidden_private_base = 0;
  uint64_t completion_signal = 0;
};

// The hardware-scheduling mode over a running CP: one HIQ (the first MEC queue the kernel left free, doorbell kDoorbellHiq) mapped
// through the KIQ, then SET_RESOURCES with the VMIDs 8..15 and the queues the kernel did not take. Processes and queues are added and
// removed; every change preempts the running list (UNMAP_QUEUES, action 0, all queues) and sends the new one (RUN_LIST), each fenced
// with QUERY_STATUS (completion status, command 2) and waited for. Thread-safe: one mutex serializes the scheduler's calls.
class AmdPolarisKfdScheduler {
 public:
  AmdPolarisKfdScheduler(allocators::IAllocator& allocator, AmdPolarisAccess& access, AmdPolarisGart& gart, AmdPolarisCp& cp,
                         driver::IRegisterSpace* doorbells, const GfxConfig& config)
      : allocator_(allocator), access_(access), gart_(gart), cp_(cp), doorbells_(doorbells), config_(config), hiq_(access, doorbells) {}
  ~AmdPolarisKfdScheduler() { stop(); }
  AmdPolarisKfdScheduler(const AmdPolarisKfdScheduler&) = delete;
  AmdPolarisKfdScheduler& operator=(const AmdPolarisKfdScheduler&) = delete;

  [[nodiscard]] KfdStatus start(bool virtual_function = false);
  // Preempts everything, unmaps the HIQ through the KIQ and frees the memory. Safe when not started.
  void stop();
  bool running() const { return running_; }
  const CpQueueId& hiq() const { return hiq_id_; }
  uint64_t queue_mask() const { return queue_mask_; }

  // A process (unique PASID 1..0xFFFF, a page directory). BadArgument, Busy (the PASID exists), NoQueue (kKfdMaxProcesses).
  [[nodiscard]] KfdStatus add_process(const KfdProcess& process);
  // Its queues go with it; the run list is sent again.
  [[nodiscard]] KfdStatus remove_process(uint32_t pasid);
  // A user queue of a process: the MQD and EOP memory are the scheduler's (GART); the ring and pointers are the user's. `id` receives
  // a handle for remove_queue. The run list is sent again.
  [[nodiscard]] KfdStatus add_queue(uint32_t pasid, const KfdQueueParams& params, uint32_t* id);
  [[nodiscard]] KfdStatus remove_queue(uint32_t id);
  uint32_t process_count() const { return process_count_; }
  uint32_t queue_count() const { return queue_count_; }
  uint64_t run_lists_sent() const { return run_lists_; }

 private:
  struct Queue {
    bool used = false;
    uint32_t pasid = 0, doorbell = 0;
    uint64_t wptr_address = 0;
    AmdPolarisGartBuffer memory;   // the MQD page, then the EOP buffer
  };
  // `preempt`: UNMAP_QUEUES (preempt, all queues) first; `run`: RUN_LIST of the IB built in run_list_ (`dwords`, `processes`); then
  // QUERY_STATUS and the wait for its fence.
  [[nodiscard]] KfdStatus send_locked(bool set_resources, bool preempt, bool run, uint32_t dwords, uint32_t processes);
  // Builds the run list of the current processes and queues, preempts the running one and sends it.
  [[nodiscard]] KfdStatus update_locked();
  void release_locked();
  int32_t find_process_locked(uint32_t pasid) const;

  allocators::IAllocator& allocator_;
  AmdPolarisAccess& access_;
  AmdPolarisGart& gart_;
  AmdPolarisCp& cp_;
  driver::IRegisterSpace* doorbells_;
  const GfxConfig& config_;
  KfdSupport support_;
  AmdPolarisCpRingMemory hiq_memory_;
  AmdPolarisCpRing hiq_;
  CpQueueId hiq_id_;
  AmdPolarisGartBuffer control_;   // the fence (0) and the run-list IB (kKfdControlRunList)
  uint32_t run_list_[kKfdRunListDwords] = {};
  uint32_t mqd_scratch_[kMqdAllocationDwords] = {};
  uint64_t queue_mask_ = 0;
  uint64_t fence_ = 0;
  KfdProcess processes_[kKfdMaxProcesses];
  uint32_t process_count_ = 0;
  Queue queues_[kKfdMaxQueues];
  uint32_t queue_count_ = 0;
  uint64_t run_lists_ = 0;
  bool running_ = false;
  bool list_active_ = false;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_polaris
