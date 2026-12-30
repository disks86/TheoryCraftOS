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

// The family's side of the i915 interface (docs/Hardware/Intel/XeHPG.md 17.2, 17.3; the wave 1 intel_mem i915 classes): the GEM object
// manager, the execbuffer's address spaces and its scheduler reach the layers of this unit (XeHpgObjects, XeHpgVms, XeHpgScheduler).
//
//  - XeHpgI915Device is one device's i915 state: the facts of 17.1 (make_i915_facts), the GEM object manager (IntelMemI915Gem) on this
//    unit's storage, the bindings registry (IntelMemI915Bindings), the device state (wedged, reset count) and the DRM sync objects. It
//    is the GEM backend, the bind backend and the VM backend:
//      * Objects: GEM_CREATE_EXT's placements become an XeHpgObjects object with deferred storage (pages are taken at first use, as
//        the reference takes them), local memory first when it is the first placement, CPU-visible local memory unless the object is
//        GPU-only. A new object reads zero with its flat CCS cleared (17.3) because XeHpgObjects clears it on the copy engine before
//        anyone sees it. When local memory is full the oldest local objects that may also live in system memory and that no VM maps
//        are evicted with their CCS (9.7) until the new one fits, else ENOSPC. Purged and freed objects go once no TLB can reach them
//        (XeHpgVms::object_busy). Userptr objects pin their pages through IXeHpgUserPages while the GEM manager holds them.
//      * Address spaces: one XeHpgVms VM per GEM_VM_CREATE / private context VM. On 12.55 to 12.71 the top 4 KiB below 2^48 holds the
//        kernel's page that the copy engine's restore blit writes (10.5, as the reference reserves one per address space), so the
//        address space handed to the bindings is [0, 2^48 - 4 KiB). There is no user range in the GGTT: every context has a full
//        PPGTT, secure batches do not exist on this family (EPERM in the execbuffer), and the CPU has no GTT aperture (9.3).
//      * Bindings: a binding is an XeHpgVms map of the object's storage (or of the userptr range) with the PAT index of 9.5 for the
//        object's cache level (or the one GEM_CREATE_EXT's set-PAT extension gave), applied at once (the execbuffer waits for no
//        earlier bind); unbinding puts the range on the scratch page and invalidates the TLBs (9.8) before it returns.
//  - XeHpgI915File is one open DRM file: its contexts (IntelMemI915File), GEM handles, sync objects and the execbuffer, and the
//    execbuffer's scheduler (IIntelMemI915Submission): a request becomes a job of an XeHpgScheduler context. Each pair of an i915
//    context and an engine has one hardware context (10.1) in the context's VM; a virtual engine (load balancing) picks the sibling
//    with the fewest of this device's contexts when its first request is made and stays there (the execlist ports of 10.3 hold a
//    context on one engine); a parallel slot runs batch b on engine b. A request's commands are the execbuffer's MI_BATCH_BUFFER_START
//    between the kernel's flushes and breadcrumbs (10.4). Priority -1023..-1 low, 0 normal, 1..1023 high (three levels: 10.3).
//  - Hangs (15.4): the guilty request fails (its fence is signalled with an error) and the context is banned when it is not
//    recoverable, or when it is bannable and hung before within kI915FastHangUs; a non-bannable context is never banned. Banned
//    contexts get EIO from the next execbuffer. GET_RESET_STATS counts guilty hangs and innocent resets per context and the device's
//    resets. Closing a non-persistent context (or its file) cancels its requests; persistent contexts run on until their work is done.
//
// The DRM layer that turns ioctl numbers into these calls, mmap() of the fake offsets, sync-file descriptors (IIntelMemSyncFiles) and
// the user pages of userptr objects (IXeHpgUserPages) are the integration's (status file, integration requests 19 and 25).
//
// process() retires finished requests, reports hangs to the files, collects the hardware contexts of i915 contexts nobody uses any more
// and frees objects whose TLBs are clean; it runs from the worker or the caller. Locks: one kernel::Mutex for this device's tables,
// taken inside the GEM manager's, the bindings' and a file's mutex (they call the backends with theirs held) and before XeHpgVms',
// XeHpgObjects' and XeHpgScheduler's. References to i915 contexts and request resources are dropped only after it is released (their
// destructors come back into the bindings and the GEM manager).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Bind.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Execbuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Info.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSyncObj.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVm.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xehpg {

class XeHpgI915File;

// A bannable, recoverable context that hangs again within this time of its previous guilty hang is banned (the document leaves the
// policy open; the status file records the choice).
inline constexpr uint64_t kI915FastHangUs = 120'000'000;

// The PAT index of 9.5 the i915 interface uses for an object's cache level: DG2 / ATS-M Llc and L3Llc 0 (write-back), Wt 2, None 3
// (uncached); Meteor Lake / Arrow Lake Llc and L3Llc 3 (one-way coherent), Wt 1, None 2 (uncached).
uint16_t i915_pat_index(const XeHpgIdentity& identity, intel_mem::I915CacheLevel level);
// What the GEM manager is told about the device (intel_mem::I915GemConfig): the GPU snoops CPU caches (PCIe on DG2 / ATS-M, the one-
// and two-way coherent PAT entries of 9.5 on Meteor Lake), PAT on the CPU, no GTT aperture (9.3), no PXP (K2), no swizzling, 64 KiB
// local pages (9.1).
intel_mem::I915GemConfig i915_gem_config(const XeHpgIdentity& identity);

struct XeHpgI915Config {
  uint64_t system_memory_bytes = 0;            // RAM user buffers may use (region 0)
  uint64_t system_free_bytes = 0;
  IXeHpgUserPages* user_pages = nullptr;       // null: GEM_USERPTR is refused (ENODEV: no MMU notifier)
  intel_mem::IIntelMemSyncFiles* sync_files = nullptr;   // the kernel's sync-file descriptors (required)
  intel_mem::IIntelMemFenceWaiter* waiter = nullptr;     // how the ioctls wait (required)
};

struct XeHpgI915Counters {
  uint32_t evictions = 0;             // local objects moved to system memory to make room
  uint32_t hardware_contexts = 0;     // XeHpgScheduler contexts made for i915 contexts
  uint32_t collected_contexts = 0;    // ... and given back
  uint32_t cancelled_contexts = 0;    // closed non-persistent contexts whose work was cancelled
  uint32_t requests = 0, skipped = 0; // queued, and skipped (the call failed or the context was closed)
};

class XeHpgI915Device final : public intel_mem::IIntelMemI915GemBackend,
                              public intel_mem::IIntelMemI915BindBackend,
                              public intel_mem::IIntelMemI915VmBackend {
 public:
  // On the running layers. Null with `*status` set: BadArgument for a missing part of `config`, NotReady when the device does not run,
  // the facts' status (make_i915_facts), OutOfMemory.
  static UniquePointer<XeHpgI915Device> create(IntelXeHpgDevice& device, XeHpgScheduler& scheduler, XeHpgObjects& objects, XeHpgVms& vms,
                                               allocators::IAllocator& allocator, const XeHpgI915Config& config, XeHpgStatus* status);
  XeHpgI915Device(IntelXeHpgDevice& device, XeHpgScheduler& scheduler, XeHpgObjects& objects, XeHpgVms& vms,
                  allocators::IAllocator& allocator, const XeHpgI915Config& config);
  // Every hardware context goes (its requests fail), every object and VM; the files must be gone first.
  ~XeHpgI915Device();
  XeHpgI915Device(const XeHpgI915Device&) = delete;
  XeHpgI915Device& operator=(const XeHpgI915Device&) = delete;

  const intel_mem::I915DeviceFacts& facts() const { return facts_; }
  intel_mem::IntelMemI915Gem& gem() { return *gem_; }
  intel_mem::IntelMemI915Bindings& bindings() { return *bindings_; }
  intel_mem::IntelMemI915DeviceState& state() { return state_; }
  intel_mem::IntelMemSyncObjects& sync() { return *sync_; }
  allocators::IAllocator& allocator() { return allocator_; }
  // The GGTT's size (GTT_SIZE of a context without a full PPGTT, which this family never has).
  uint64_t ggtt_total();

  // See the top of the file.
  void process();
  [[nodiscard]] bool start_worker();
  void stop_worker();

  // The storage of a GEM object (mmap() of its fake offset by the DRM layer; tests): its pages are taken if it has none. BadArgument for
  // an object without storage of this unit (userptr, imported); the storage's status.
  [[nodiscard]] XeHpgStatus object_backing(const intel_mem::IntelMemI915Object& object, XeHpgBacking* out);
  // The XeHpgVms VM behind a VM token, the scheduler context of (i915 context, engine index), for tests and fault reports.
  [[nodiscard]] bool vm_id(uint64_t token, uint32_t* vm);
  [[nodiscard]] bool hardware_context(const intel_mem::IntelMemI915Context& context, uint32_t engine, uint32_t* id);
  uint32_t hardware_context_count();
  uint32_t pending_requests();
  uint32_t doomed_objects();
  XeHpgI915Counters counters();
  // The scheduler's engine index of an i915 (class, uabi instance) (17.1 numbers them across both GTs). False when there is none.
  [[nodiscard]] bool engine_of(uint16_t engine_class, uint16_t instance, uint32_t* index) const;

  // intel_mem::IIntelMemI915GemBackend (called with the GEM manager's mutex held, see IntelMemI915Gem.hpp).
  [[nodiscard]] int32_t init_object(intel_mem::IntelMemI915Object& object) override;
  void release_object(intel_mem::IntelMemI915Object& object) override;
  [[nodiscard]] int32_t get_pages(intel_mem::IntelMemI915Object& object) override;
  void put_pages(intel_mem::IntelMemI915Object& object, bool discard) override;
  [[nodiscard]] int32_t read_object(intel_mem::IntelMemI915Object& object, uint64_t offset, ByteView out) override;
  [[nodiscard]] int32_t write_object(intel_mem::IntelMemI915Object& object, uint64_t offset, ConstByteView in) override;
  void clflush(intel_mem::IntelMemI915Object& object) override;
  void flush_ggtt_writes() override;
  void aperture(uint64_t* total, uint64_t* unavailable) override;
  [[nodiscard]] int32_t tiling_changed(intel_mem::IntelMemI915Object& object) override;
  [[nodiscard]] int32_t cache_level_changed(intel_mem::IntelMemI915Object& object) override;
  [[nodiscard]] int32_t map_shmem(intel_mem::IntelMemI915Object& object, uint64_t offset, uint64_t size, bool wc, uint64_t* address) override;
  bool user_range_ok(uint64_t address, uint64_t size) override;
  [[nodiscard]] int32_t userptr_probe(uint64_t address, uint64_t size) override;
  bool can_map_read_only() override { return false; }   // XeHpgVms has no read-only mappings (integration request 20)
  bool has_mmu_notifier() override { return config_.user_pages != nullptr; }

  // intel_mem::IIntelMemI915BindBackend (called with an address space's mutex held).
  [[nodiscard]] int32_t bind(uint64_t space, intel_mem::IntelMemI915Object& object, uint64_t address, uint8_t tables) override;
  void unbind(uint64_t space, uint64_t address, uint64_t bytes, uint8_t tables) override;
  // Fence registers exist on gen 2 / 3 only (9.4 of MemoryAndSubmission.md); the bindings never ask for one here (no tiling fences).
  [[nodiscard]] int32_t pin_fence(uint64_t owner, const intel_mem::FenceRegion& region) override;
  void unpin_fence(uint64_t owner) override;
  void release_fence(uint64_t owner) override;

  // intel_mem::IIntelMemI915VmBackend (called with a file's mutex held).
  [[nodiscard]] int32_t create_vm(uint64_t* token, uint64_t* total) override;
  void destroy_vm(uint64_t token) override;

 private:
  friend class XeHpgI915File;

  // GEM storage (object.backend_token is the record's key).
  struct Record {
    explicit Record(allocators::IAllocator& a) : pages(a) {}
    intel_mem::I915ObjectKind kind = intel_mem::I915ObjectKind::Ttm;
    uint64_t storage = 0;            // XeHpgObjects token (Shmem, Ttm)
    uint64_t size = 0;
    bool may_local = false, may_system = true;
    // Userptr: the pages pinned while the GEM manager holds them.
    uint64_t user_address = 0;
    uint64_t pin = 0;
    bool pinned = false;
    List<uint64_t> pages;
  };
  struct Vm {
    uint32_t id = 0;
    uint64_t reserved_object = 0;    // the page at kReservedVa (0: none)
    uint64_t generation = 1;         // changes with every bind and unbind
  };
  // One hardware context of an i915 context.
  struct Hw {
    uint64_t candidates = 0;         // the engines the slot may run on (bit per scheduler engine index)
    uint32_t engine = 0;
    uint32_t context = 0;            // XeHpgScheduler context
    uint64_t vm = 0;                 // the VM token
    uint64_t seen_generation = 0;    // the VM's generation at the last job
    uint16_t user_class = 0;         // the i915 class of its engine (the request fences')
    XeHpgPriority priority = XeHpgPriority::Normal;
    uint32_t seen_guilty = 0, seen_innocent = 0;
  };
  struct Entry {
    explicit Entry(allocators::IAllocator& a) : hw(a) {}
    const void* file = nullptr;      // the XeHpgI915File whose context it is
    SharedPointer<intel_mem::IntelMemI915Context> context;   // held once a request was queued
    List<Hw> hw;
    uint32_t pending_guilty = 0, pending_innocent = 0;      // not reported to the file yet
    uint64_t last_guilty_us = 0;
    bool cancelled = false;
  };
  struct Request {
    explicit Request(allocators::IAllocator& a) : waits(a) {}
    uint64_t entry = 0;              // the context's key
    uint32_t context = 0;            // the XeHpgScheduler context it runs on
    uint32_t hw = 0;                 // index into the entry's hw list
    uint64_t vm = 0;
    SharedPointer<intel_mem::IntelMemDmaFence> fence;
    List<SharedPointer<intel_mem::IntelMemDmaFence>> waits;
    SharedPointer<intel_mem::IntelMemDmaFence> wait;   // `waits` merged by emit()
    bool reserved = false;                             // emit() reserved the scheduler's job slot
    uint32_t payload[kMaxJobPayloadDwords] = {};
    uint32_t payload_count = 0;
  };
  // A queued request's resources, kept until its fence has signalled.
  struct InFlight {
    SharedPointer<intel_mem::IntelMemDmaFence> fence;
    SharedPointer<intel_mem::I915RequestResources> resources;
  };

  [[nodiscard]] XeHpgStatus init();
  Record* find_record(const intel_mem::IntelMemI915Object& object);
  [[nodiscard]] XeHpgStatus make_room();
  void free_doomed_locked();
  [[nodiscard]] int32_t pin_user_locked(Record& r);
  void unpin_user_locked(Record& r);
  [[nodiscard]] int32_t storage_view(Record& r, uint64_t offset, uint64_t bytes, uint8_t** out);
  [[nodiscard]] int32_t reserve_page(Vm& vm);
  // The submission side, for XeHpgI915File.
  uint32_t ring_space(const void* file, intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                      SharedPointer<intel_mem::IntelMemDmaFence>* oldest);
  [[nodiscard]] int32_t create_request(const void* file, intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines,
                                       uint32_t batch, const intel_mem::I915RequestParams& params, intel_mem::I915RequestSlot* slot);
  [[nodiscard]] int32_t await(intel_mem::I915RequestSlot& slot, const SharedPointer<intel_mem::IntelMemDmaFence>& fence, bool submit_only);
  [[nodiscard]] int32_t emit(intel_mem::I915RequestSlot& slot, ArrayView<const uint32_t> dwords);
  void queue(intel_mem::I915RequestSlot& slot, bool skip, SharedPointer<intel_mem::I915RequestResources> resources);
  void chipset_flush();
  // The candidates of batch `batch` of `engines` as scheduler engine indices; false for an engine the device does not have.
  [[nodiscard]] bool candidates(const intel_mem::I915ExecEngines& engines, uint32_t batch, uint64_t* mask) const;
  [[nodiscard]] int32_t hardware_for(Entry& entry, intel_mem::IntelMemI915Context& context, uint64_t mask, const intel_mem::I915RequestParams& params,
                                     uint32_t* index);
  [[nodiscard]] bool requested_locked(uint64_t key);   // a request not queued yet belongs to the entry
  void destroy_entry_locked(Entry& entry);
  void drop_request_locked(uint64_t token);
  // A file's view: reports its hangs to `contexts`, cancels its closed non-persistent contexts (all of its contexts with `closing`).
  void sync_file(const void* file, intel_mem::IntelMemI915File& contexts, bool closing);

  IntelXeHpgDevice& device_;
  XeHpgScheduler& scheduler_;
  XeHpgObjects& objects_;
  XeHpgVms& vms_;
  allocators::IAllocator& allocator_;
  XeHpgI915Config config_;
  intel_mem::I915DeviceFacts facts_;
  intel_mem::I915GemConfig gem_config_;
  intel_mem::IntelMemI915DeviceState state_;
  UniquePointer<intel_mem::IntelMemI915Gem> gem_;
  UniquePointer<intel_mem::IntelMemI915Bindings> bindings_;
  UniquePointer<intel_mem::IntelMemSyncObjects> sync_;

  kernel::Mutex mutex_;
  bool reserved_page_ = false;                       // 12.55 to 12.71 (10.5)
  Dictionary<uint64_t, SharedPointer<Record>> records_;
  List<uint64_t> record_order_;                      // storage tokens in creation order (eviction: oldest first)
  List<uint64_t> doomed_;                            // storage freed once no TLB can reach it
  Dictionary<uint64_t, Vm> vms_by_token_;
  Dictionary<uint64_t, SharedPointer<Entry>> entries_;   // by the i915 context's address
  Dictionary<uint64_t, SharedPointer<Request>> requests_;
  List<InFlight> in_flight_;
  uint32_t engine_contexts_[2 * kMaxEngines] = {};   // hardware contexts per scheduler engine (virtual-engine balancing)
  uint32_t uabi_[5][2 * kMaxEngines];                // (i915 class, uabi instance) -> scheduler engine index (kNoEngine: none)
  uint32_t seen_hangs_ = 0;
  uint64_t next_token_ = 0;
  XeHpgI915Counters counters_;
  kernel::Thread* worker_ = nullptr;
  kernel::Event wake_{true};
  bool stopping_ = false;
  static void worker_main(void* context);
  static constexpr uint32_t kNoEngine = 0xFFFFFFFFu;
};

// One open DRM file.
class XeHpgI915File final : private intel_mem::IIntelMemI915Submission {
 public:
  explicit XeHpgI915File(XeHpgI915Device& device);
  // Its non-persistent contexts' requests are cancelled; the persistent ones run on (process() collects them).
  ~XeHpgI915File();
  XeHpgI915File(const XeHpgI915File&) = delete;
  XeHpgI915File& operator=(const XeHpgI915File&) = delete;

  // The default context (IntelMemI915File::open): 0, ENOMEM, the VM backend's error.
  [[nodiscard]] int32_t open();

  intel_mem::IntelMemI915File& contexts() { return contexts_; }
  intel_mem::IntelMemI915GemFile& objects() { return objects_; }
  intel_mem::IntelMemSyncObjFile& syncobjs() { return syncobjs_; }
  // DRM_IOCTL_I915_GEM_EXECBUFFER2(_WR). `nonblocking`: the file's O_NONBLOCK.
  [[nodiscard]] int32_t execbuffer(intel_mem::uapi_i915::I915GemExecbuffer2* args, const intel_mem::IntelMemCaller& caller,
                                   intel_mem::IIntelMemUserMemory& user, bool nonblocking);
  // GEM_CONTEXT_DESTROY: a non-persistent context's requests are cancelled at once.
  [[nodiscard]] int32_t context_destroy(const intel_mem::uapi_i915::I915GemContextDestroy& arg);
  // GET_RESET_STATS with the hangs process() saw since the last call.
  [[nodiscard]] int32_t reset_stats(intel_mem::uapi_i915::I915ResetStats* arg, const intel_mem::IntelMemCaller& caller);

 private:
  uint32_t ring_space(intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                      SharedPointer<intel_mem::IntelMemDmaFence>* oldest) override {
    return device_.ring_space(this, context, engines, batch, oldest);
  }
  [[nodiscard]] int32_t create_request(intel_mem::IntelMemI915Context& context, const intel_mem::I915ExecEngines& engines, uint32_t batch,
                                       const intel_mem::I915RequestParams& params, intel_mem::I915RequestSlot* slot) override {
    return device_.create_request(this, context, engines, batch, params, slot);
  }
  [[nodiscard]] int32_t await(intel_mem::I915RequestSlot& slot, const SharedPointer<intel_mem::IntelMemDmaFence>& fence,
                              bool submit_only) override {
    return device_.await(slot, fence, submit_only);
  }
  [[nodiscard]] int32_t emit(intel_mem::I915RequestSlot& slot, ArrayView<const uint32_t> dwords) override {
    return device_.emit(slot, dwords);
  }
  void queue(intel_mem::I915RequestSlot& slot, bool skip, SharedPointer<intel_mem::I915RequestResources> resources) override {
    device_.queue(slot, skip, static_cast<SharedPointer<intel_mem::I915RequestResources>&&>(resources));
  }
  void chipset_flush() override { device_.chipset_flush(); }

  XeHpgI915Device& device_;
  intel_mem::IntelMemI915File contexts_;
  intel_mem::IntelMemI915GemFile objects_;
  intel_mem::IntelMemSyncObjFile syncobjs_;
  intel_mem::IntelMemI915Execbuffer execbuffer_;
};

}  // namespace hardware::intel_xehpg
