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

// The compute interface /dev/kfd (docs/Hardware/AMD/AmdgpuCore.md 17.2, AmdgpuCore.Kfd.md) in the parts that are the driver's own
// rules rather than plumbing: the gpu_id of a GPU (CRC-16 of its identity, made unique), the per-node queue sizes (waves, control
// stack, CWSR area, debugger area, EOP), the process apertures, the /dev/kfd mmap offsets and their mapping rules, the process
// doorbell slice and a queue's doorbell offset, CREATE_QUEUE (the argument rules, the SDMA engine bound and the exact-mapping rule
// for every queue buffer), ALLOC_MEMORY_OF_GPU (the argument rules and the 64-bit handle), and the events of 17.2.5 (signal page,
// IDs, CPU and GPU signalling, the interrupt-to-event lookup, WAIT_EVENTS with ages and exception data, the reset and VM-fault
// notifications).
// Errors are the negative Linux errno values of `uapi_err` (AmdCoreUapi.hpp).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

// --- gpu_id (17.2.2) -----------------------------------------------------------------------------------------------------------------
// The kernel's crc16: reflected polynomial 0xA001, initial value `crc`, no final XOR.
uint16_t kfd_crc16(uint16_t crc, ConstByteView bytes);

struct KfdGpuIdentity {
  uint32_t devfn = 0;                      // PCI device << 3 | function
  uint16_t subsystem_vendor = 0, subsystem_device = 0;
  uint32_t domain = 0;
  uint16_t device_id = 0;
  uint8_t bus = 0;
  uint64_t local_mem_bytes = 0;            // private + public VRAM
  uint32_t first_xcc = 0, xcc_count = 1;   // lowest set bit of the XCC mask and the number of bits
};
// The 16-bit hash (CRC-16 over the eight little-endian words of 17.2.2).
uint32_t kfd_gpu_id_hash(const KfdGpuIdentity& gpu);
// The gpu_id: the hash, with 0 replaced by 1 and a value in `in_use` replaced by the next one (wrapping past 0xFFFF to 1). Empty
// only when every non-zero 16-bit value is in use.
[[nodiscard]] Optional<uint32_t> kfd_assign_gpu_id(uint32_t hash, ArrayView<const uint32_t> in_use);

// --- node sizes (17.2.4) -------------------------------------------------------------------------------------------------------------
struct KfdNodeShape {
  uint32_t gfx_target_version = 0;   // major * 10000 + minor * 100 + stepping
  uint32_t cu_per_xcc = 0;
  uint32_t array_count = 0, simd_arrays_per_engine = 0;   // per XCC: array_count / simd_arrays_per_engine shader engines
  uint32_t lds_size_kb = 0;
  uint32_t page_bytes = 4096;        // CPU page size
};
struct KfdNodeSizes {
  bool cwsr = false;                 // CWSR supported (version 80001 and later); every size below is 0 when not
  uint32_t waves = 0;
  uint32_t ctl_stack_bytes = 0;
  uint32_t wg_data_bytes = 0;        // per CU
  uint32_t cwsr_bytes = 0;
  uint32_t debug_memory_bytes = 0;
};
// Empty for a version the formulas of 17.2.4 do not cover (above 120501) or a malformed shape (no arrays per engine).
[[nodiscard]] Optional<KfdNodeSizes> kfd_node_sizes(const KfdNodeShape& node);
// The node's EOP buffer size: 4096 bytes, 0x8000 on Tonga.
constexpr uint32_t kfd_eop_bytes(bool tonga) { return tonga ? 0x8000u : 4096u; }

// --- apertures (17.2.1) --------------------------------------------------------------------------------------------------------------
enum class KfdApertureClass : uint8_t { kCikVi, kGc9To12_0, kGc12_1 };
struct KfdApertures {
  uint64_t lds_base = 0, lds_limit = 0, scratch_base = 0, scratch_limit = 0, gpuvm_base = 0, gpuvm_limit = 0;
};
struct KfdApertureInputs {
  KfdApertureClass gpu = KfdApertureClass::kGc9To12_0;
  uint64_t vm_bytes = 0;            // the VM size
  uint64_t hole_start = 0;          // start of the VA hole (GC 9 and later)
  uint64_t shared_base = 0, shared_limit = 0, private_base = 0, private_limit = 0;   // GC 12.1: the GMC apertures
};
inline constexpr uint64_t kKfdGpuvmBase = 64 * 1024;   // the reserved bottom (9.10)
KfdApertures kfd_apertures(const KfdApertureInputs& in);
// kfd_process_device_apertures (56 bytes). False when `out` is too short.
[[nodiscard]] bool kfd_encode_apertures(const KfdApertures& a, uint32_t gpu_id, ByteView out);

// --- mmap offsets (17.2.3) -----------------------------------------------------------------------------------------------------------
enum class KfdMmapType : uint8_t { kMmio = 0, kReservedMem = 1, kEvents = 2, kDoorbell = 3 };
constexpr uint64_t kfd_mmap_offset(KfdMmapType type, uint32_t gpu_id, uint64_t offset = 0) {
  return uint64_t{static_cast<uint8_t>(type)} << 62 | (uint64_t{gpu_id} & 0xFFFF) << 46 | (offset & ((uint64_t{1} << 46) - 1));
}
constexpr KfdMmapType kfd_mmap_type(uint64_t offset) { return static_cast<KfdMmapType>(offset >> 62); }
constexpr uint32_t kfd_mmap_gpu_id(uint64_t offset) { return static_cast<uint32_t>(offset >> 46) & 0xFFFF; }
// The mmap of /dev/kfd: a doorbell mapping must be the process doorbell slice long; an MMIO (HDP flush) mapping one page, with
// 4 KiB pages; the events and reserved-memory types are no longer supported (EINVAL). `gpu_known`: the gpu_id names a GPU of the
// process (ENODEV otherwise for doorbell and MMIO).
[[nodiscard]] int kfd_check_mmap(uint64_t offset, uint64_t length, bool gpu_known, uint64_t doorbell_slice_bytes, uint32_t page_bytes);

// --- doorbells (17.2.4) --------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kKfdMaxQueuesPerProcess = 1024;
// The process doorbell slice: doorbell size (8 bytes on GC 9 and later, 4 before) * 1024 queues, page aligned; with the MES the MES
// process slice (`mes_slice_bytes`).
uint64_t kfd_doorbell_slice_bytes(bool soc15, bool mes, uint64_t mes_slice_bytes, uint32_t page_bytes);
// CREATE_QUEUE's doorbell_offset: the doorbell mmap offset of the GPU, and on GC 9 and later the byte offset of the queue's doorbell
// (`doorbell_dword` in 32-bit units) inside the slice.
uint64_t kfd_queue_doorbell_offset(uint32_t gpu_id, bool soc15, uint32_t doorbell_dword, uint64_t slice_bytes);

// --- CREATE_QUEUE (17.2.4) -----------------------------------------------------------------------------------------------------------
struct KfdCreateQueueArgs {
  uint64_t ring_base_address = 0, write_pointer_address = 0, read_pointer_address = 0, doorbell_offset = 0;
  uint32_t ring_size = 0, gpu_id = 0, queue_type = 0, queue_percentage = 0, queue_priority = 0, queue_id = 0;
  uint64_t eop_buffer_address = 0, eop_buffer_size = 0, ctx_save_restore_address = 0;
  uint32_t ctx_save_restore_size = 0, ctl_stack_size = 0, sdma_engine_id = 0, metadata_ring_size = 0;
};
// From the caller's 96 bytes (false when shorter).
[[nodiscard]] bool kfd_decode_create_queue(ConstByteView bytes, KfdCreateQueueArgs& out);
// The outputs: queue_id and doorbell_offset written into the argument bytes.
[[nodiscard]] bool kfd_encode_create_queue_result(ByteView bytes, uint32_t queue_id, uint64_t doorbell_offset);

enum class KfdQueueKind : uint8_t { kCompute, kSdma, kSdmaXgmi, kSdmaByEngineId };
struct KfdQueueProperties {
  KfdQueueKind kind = KfdQueueKind::kCompute;
  bool aql = false;
  bool active = false;                 // percentage, size and address all non-zero: mapped; otherwise kept unmapped
  uint32_t percentage = 0, target_xcc = 0, priority = 0;
  uint64_t ring_address = 0;
  uint32_t ring_size = 0;              // raised to at least 1024
  uint32_t metadata_ring_size = 0;     // AQL only
  uint64_t read_pointer = 0, write_pointer = 0;
  uint64_t eop_address = 0, eop_size = 0;
  uint64_t ctx_save_address = 0;
  uint32_t ctx_save_size = 0, ctl_stack_size = 0, sdma_engine_id = 0;
};
// The argument rules, in the reference's order: percentage (bits 7:0) at most 100, priority at most 15, a ring address the caller can
// reach, a ring size that is a power of two or 0 (then raised to 1024), a metadata size that is a power of two or 0, reachable read
// and write pointers, EOP and context-save addresses (when given), and a known type (ENOTSUPP). `user_limit`: the end of the
// caller's address space (an address is reachable when the 8- or 4-byte access ends at or below it).
[[nodiscard]] int kfd_queue_properties(const KfdCreateQueueArgs& args, uint64_t user_limit, KfdQueueProperties& out);

struct KfdNodeQueueInfo {
  uint32_t gfx_target_version = 0;
  uint32_t eop_bytes = 4096;
  uint32_t ctl_stack_bytes = 0, cwsr_bytes = 0, debug_memory_bytes = 0;
  uint32_t xcc_count = 1;
  uint32_t sdma_engines = 0, xgmi_sdma_engines = 0;
  uint32_t page_bytes = 4096;          // CPU page size
};
// SDMA_BY_ENG_ID: the engine must be below the PCIe plus XGMI SDMA engines.
[[nodiscard]] int kfd_check_sdma_engine(const KfdQueueProperties& queue, const KfdNodeQueueInfo& node);

// The process VM (the render node's per-file VM): the mapping that contains a GPU virtual address, in 4 KiB GPU pages.
struct KfdMapping {
  uint64_t first_page = 0, last_page = 0;
};
class IKfdVm {
 public:
  virtual Optional<KfdMapping> lookup(uint64_t va) = 0;

 protected:
  constexpr IKfdVm() = default;
  ~IKfdVm() = default;
};
// One queue buffer: `va` must start a mapping, and when `expected_bytes` is not 0 the mapping must be exactly that long.
[[nodiscard]] int kfd_check_queue_buffer(IKfdVm& vm, uint64_t va, uint64_t expected_bytes);
// The process's SVM ranges as the CWSR check sees them (17.2.6): whether the CPU pages [first_page, first_page + pages) are all in
// SVM ranges that are mapped on this GPU, accessible to it (ACCESS or ACCESS_IN_PLACE) and GPU_ALWAYS_MAPPED.
class IKfdQueueSvm {
 public:
  [[nodiscard]] virtual bool cwsr_covered(uint64_t first_page, uint64_t pages) = 0;

 protected:
  constexpr IKfdQueueSvm() = default;
  ~IKfdQueueSvm() = default;
};
// Every buffer of a new queue: write and read pointers (one page each), the ring (page_align(ring + metadata); on GFX 7/8 AQL queues
// page_align(ring / 2)), and for compute queues the EOP buffer (when given: at least the node's EOP size, mapping of its page-aligned
// size), the control stack size equal to the node's, the CWSR size at least the node's, and the CWSR area of
// page_align((size + debugger area) * XCCs): one exact mapping, or else (with `svm`) SVM ranges that cover it.
[[nodiscard]] int kfd_check_queue_buffers(IKfdVm& vm, const KfdQueueProperties& queue, const KfdNodeQueueInfo& node,
                                          IKfdQueueSvm* svm = nullptr);

// --- ALLOC_MEMORY_OF_GPU (17.2.3) ----------------------------------------------------------------------------------------------------
struct KfdAllocArgs {
  uint64_t va_addr = 0, size = 0, handle = 0, mmap_offset = 0;
  uint32_t gpu_id = 0, flags = 0;
};
[[nodiscard]] bool kfd_decode_alloc_memory(ConstByteView bytes, KfdAllocArgs& out);
[[nodiscard]] bool kfd_encode_alloc_memory_result(ByteView bytes, uint64_t handle, uint64_t mmap_offset);
// The SVM ranges of the process (CPU pages): whether [first_page, last_page] overlaps one.
class IKfdSvmRanges {
 public:
  [[nodiscard]] virtual bool overlaps(uint64_t first_page, uint64_t last_page) = 0;

 protected:
  constexpr IKfdSvmRanges() = default;
  ~IKfdSvmRanges() = default;
};
struct KfdAllocDevice {
  bool primary_context = true;       // false: a secondary context of CREATE_PROCESS (no USERPTR)
  bool gpu_known = true;             // the gpu_id names a GPU of the process
  bool large_bar = true;             // all VRAM is CPU-visible
  uint64_t doorbell_slice_bytes = 0;
  bool mmio_remap_available = true;  // the HDP flush page exists
  uint32_t page_bytes = 4096;
};
// The rules, in the reference's order: a size, no USERPTR in a secondary context (EOPNOTSUPP), no overlap with an SVM range for the
// VA (skipped for VRAM without a VA) nor for a USERPTR's CPU address (EADDRINUSE), a known GPU, PUBLIC VRAM only with a large BAR,
// DOORBELL exactly the doorbell slice, MMIO_REMAP exactly one 4 KiB page (ENOMEM without the page or with larger CPU pages), and
// exactly one memory-type flag.
[[nodiscard]] int kfd_check_alloc_memory(const KfdAllocArgs& args, const KfdAllocDevice& device, IKfdSvmRanges& svm);
// The same rules in the two parts the ioctl runs on either side of binding the process to the GPU: the request (size to the PUBLIC
// VRAM rule) and the kind (DOORBELL, MMIO_REMAP and the single memory-type flag).
[[nodiscard]] int kfd_check_alloc_memory_request(const KfdAllocArgs& args, const KfdAllocDevice& device, IKfdSvmRanges& svm);
[[nodiscard]] int kfd_check_alloc_memory_kind(const KfdAllocArgs& args, const KfdAllocDevice& device);
// The 64-bit handle: gpu_id << 32 | object index.
constexpr uint64_t kfd_memory_handle(uint32_t gpu_id, uint32_t index) { return uint64_t{gpu_id} << 32 | index; }
constexpr uint32_t kfd_handle_gpu_id(uint64_t handle) { return static_cast<uint32_t>(handle >> 32); }
constexpr uint32_t kfd_handle_index(uint64_t handle) { return static_cast<uint32_t>(handle); }

// --- events (17.2.5) -----------------------------------------------------------------------------------------------------------------
inline constexpr uint64_t kKfdUnsignaledSlot = 0xFFFFFFFFFFFFFFFFull;
inline constexpr uint32_t kKfdSignalEventLimit = 4096;
inline constexpr uint32_t kKfdFirstNonSignalEventId = 0x40000000u;
inline constexpr uint32_t kKfdLastNonSignalEventId = 0x7FFFFFFFu;
inline constexpr uint32_t kKfdWaitInfinite = 0xFFFFFFFFu;

struct KfdMemoryException {
  uint32_t not_present = 0, read_only = 0, no_execute = 0, imprecise = 0;
  uint64_t va = 0;
  uint32_t gpu_id = 0, error_type = 0;
};
struct KfdHwException {
  uint32_t reset_type = 0, reset_cause = 0, memory_lost = 0, gpu_id = 0;
};
struct KfdEventCreated {
  uint32_t event_id = 0, trigger_data = 0, slot_index = 0;
  uint64_t page_offset = 0;   // the events mmap type for signal and debug events
};
// One entry of WAIT_EVENTS (kfd_event_data): the ID and, for signal events, the last event age seen (0: not used). After the wait an
// activated event has its exception data or its current age filled in.
struct KfdWaitEntry {
  uint32_t event_id = 0;
  uint64_t last_event_age = 0;
  KfdMemoryException memory;
  KfdHwException hw;
};
[[nodiscard]] bool kfd_decode_event_data(ConstByteView bytes, KfdWaitEntry& out);   // 48 bytes
[[nodiscard]] bool kfd_encode_event_data(const KfdWaitEntry& entry, uint32_t type, ByteView out);

// The events of one KFD process. Every operation takes the process's event mutex, so it is called from threads and deferred work
// (the IH bottom half), never from a hard interrupt handler.
class AmdCoreKfdEvents {
 public:
  AmdCoreKfdEvents(allocators::IAllocator& allocator, const driver::ITimeSource& time);
  AmdCoreKfdEvents(const AmdCoreKfdEvents&) = delete;
  AmdCoreKfdEvents& operator=(const AmdCoreKfdEvents&) = delete;

  // The signal page from the first CREATE_EVENT that passes one: `slots` is the kernel mapping of the user buffer (one 64-bit slot
  // per signal event; slots past 4096 are not used). Every slot is set to "not signalled". EINVAL when a page is already set.
  [[nodiscard]] int set_signal_page(ArrayView<uint64_t> slots);
  bool has_signal_page() const;

  // CREATE_EVENT. Signal and debug events take the lowest free ID from 1 below the number of mapped slots (ID 0 is reserved for
  // interrupts without a context ID): ENOMEM without a signal page, ENOSPC when the slots are used up. Other types take IDs from
  // 0x40000000. An unknown type is EINVAL.
  [[nodiscard]] int create(uint32_t type, bool auto_reset, KfdEventCreated& out);
  [[nodiscard]] int destroy(uint32_t event_id);
  // SET_EVENT / RESET_EVENT: only signal events (EINVAL otherwise and for an unknown ID).
  [[nodiscard]] int set(uint32_t event_id);
  [[nodiscard]] int reset(uint32_t event_id);

  // The GPU's signal (CP end-of-pipe with the event ID as context, SQ message, SDMA trap): `partial_id` carries the low
  // `valid_bits` bits of the event ID (0 bits: none). The event whose slot is signalled and whose ID matches is set; when none
  // matches, every signal or debug event whose slot is not all-ones is set. `mailbox_updated`: the firmware wrote the slot before the
  // interrupt (a full ID with an unsignalled slot is then ignored). Returns the number of events set.
  uint32_t signal_from_interrupt(uint32_t partial_id, uint32_t valid_bits, bool mailbox_updated);

  // After a reset of the GPU `gpu_id`: every HW_EXCEPTION event gets (whole-GPU reset, cause hang 0 or ECC 1, memory lost); with an
  // SRAM ECC cause every MEMORY event is set too (error type SRAM ECC, imprecise).
  void signal_reset(uint32_t gpu_id, bool ecc, bool memory_lost);
  // After a VM fault on `gpu_id`: every MEMORY event gets the fault (address and flags).
  void signal_vm_fault(const KfdMemoryException& fault);

  // WAIT_EVENTS: wait for any or all of `entries`, `timeout_ms` 0 polls, 0xFFFFFFFF waits forever. `result`: COMPLETE 0, TIMEOUT 1,
  // FAIL 2 (an event was destroyed while waited for). EINVAL for an unknown ID or more than 4096 entries.
  [[nodiscard]] int wait(ArrayView<KfdWaitEntry> entries, bool all, uint32_t timeout_ms, uint32_t& result);

  uint32_t count() const;
  // The state of one event (for tests and the debugger): empty when unknown.
  struct State {
    uint32_t type = 0;
    bool auto_reset = false, signaled = false;
    uint64_t age = 0;
  };
  [[nodiscard]] Optional<State> state(uint32_t event_id) const;

 private:
  struct Event {
    uint32_t type = 0;
    bool auto_reset = false;
    bool signaled = false;
    uint32_t waiters = 0;
    uint64_t age = 1;
    uint64_t serial = 0;   // tells a recreated ID from the event a waiter registered with
    KfdMemoryException memory;
    KfdHwException hw;
  };
  void set_locked(Event& event);
  bool set_from_interrupt_locked(uint32_t id);
  uint64_t slot(uint32_t id) const;

  allocators::IAllocator& allocator_;
  const driver::ITimeSource& time_;
  mutable kernel::Mutex lock_;
  kernel::ConditionVariable changed_;
  Dictionary<uint32_t, Event> events_;
  ArrayView<uint64_t> page_;     // the signal page (kernel mapping of user memory written by the GPU)
  uint32_t signal_count_ = 1;    // signal and debug events, plus the reserved ID 0
  uint64_t next_serial_ = 1;
};

}  // namespace hardware::amd_core
