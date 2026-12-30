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

// The address spaces of user space (docs/Hardware/Intel/XeHPG.md 9.4, 9.5, 9.8, 17.2 "address space"): one IntelMemPpgtt per VM with
// this family's options (four levels, 48 bits, a scratch page behind every unmapped address: Wa_22014953428), and the binds of 17.2:
//
//  - map an object (XeHpgObjects) at [start, end) from an offset, with a PAT index of 9.5: local memory with 64 KiB pages (PS64, 9.4;
//    start, end and offset 64 KiB aligned for any object that may live in local memory, 9.1), system memory with 4 KiB pages; an
//    object with deferred backing gets its storage at its first bind;
//  - map user memory ("userptr"): the pages are pinned through IXeHpgUserPages when the bind is made (so that a range that is not
//    mapped fails the call), mapped with 4 KiB pages, re-pinned and re-mapped when the process's mapping changed (repin_userptrs, before
//    an exec), and given back only once no TLB can hold them;
//  - null mappings (9.4 bit 9: reads return zero, writes are dropped; sparse binding);
//  - unmap any range (pieces of mappings stay mapped as they were: no page of a surviving piece leaves the table);
//  - prefetch: an object moved to the region asked for (9.7 eviction and restore through XeHpgObjects) and mapped again.
//
// A bind runs once the fences it waits for have signalled (at once when they have; else from process(), the worker or the caller), in
// order with the binds of the same bind queue, and its steps are applied in order. When any of them fails, the VM's mappings are put back
// as they were before the bind, and its fence fails. After a bind that removed or changed present entries (9.4: "after removing or
// changing a valid mapping, invalidate the TLBs before the memory is reused"), the TLBs of every engine of every GT are invalidated with
// the registers of 9.8 (IntelMemTlb: all forcewake domains held, per-class registers, multicast on the primary GT, 100 us busy poll,
// 4 ms in all) before the bind's fence signals and before pinned user pages go back. When that invalidation fails, the pages and the
// objects that were unmapped are held (object_busy) until an invalidation succeeds.
//
// Not used: 2 MiB and 1 GiB leaves. driver::PageTableBuilder cannot replace a block entry by a table in one store, so unmapping part of
// a 2 MiB leaf would leave the rest of it on the scratch page for a moment while the GPU may use it (status file, open gaps). Read-only
// mappings: IntelMemPpgtt refuses them from graphics version 11 although 9.4 has a writable bit (integration request): Unsupported.
//
// Eviction (9.7) needs every mapping of the object off the GPU first: unbind_object_pages() puts its mappings in every VM on the scratch
// page and invalidates the TLBs; after XeHpgObjects::evict / restore, revalidate(vm) maps them at the new place (before the next exec).
// The object must also be idle (no job using it): that is the caller's (its fences are among the bind's waits, or waited for).
//
// Thread-safe: one kernel::Mutex for every VM, held while a bind is applied (including the TLB invalidation's poll, at most 4 ms, and
// the copies of a prefetch). Lock order: this mutex, then XeHpgObjects' own.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgObjects.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_mem {
class IntelMemTlb;
}

namespace hardware::intel_xehpg {

inline constexpr uint64_t kVmAddressLimit = 1ull << 48;   // 9.4: 48-bit virtual addresses
inline constexpr uint64_t kUserPage = 4096;
inline constexpr uint32_t kPrefetchSystem = 0, kPrefetchLocal = 1;   // region instances (17.1: 0 system, 1 local memory)
inline constexpr uint32_t kPrefetchPreferred = 0xFFFFFFFFu;          // DRM_XE_CONSULT_MEM_ADVISE_PREF_LOC: the object's own placement

// The pages of user memory a userptr binding maps: what the DRM layer gives (get_user_pages with an MMU notifier in the reference;
// integration request 19). Called with the VM mutex held, from the thread of the ioctl that binds or re-pins.
class IXeHpgUserPages {
 public:
  // Pins the 4 KiB pages of [address, address + 4096 * pages.size()) of the calling process for device reads and writes and gives the
  // bus address of each in `pages`. Ok with `*handle`; Fault when part of the range is not mapped or not writable; OutOfMemory.
  [[nodiscard]] virtual XeHpgStatus pin(uint64_t address, ArrayView<uint64_t> pages, uint64_t* handle) = 0;
  // The pages go back to the process. Called once per handle, when no TLB of the device can reach them any more.
  virtual void unpin(uint64_t handle) = 0;
  // Whether the process's mapping of the pinned range changed since the pin (munmap, mremap, copy on write): the pinned pages are still
  // valid memory until unpin(), but no longer what the process sees at those addresses.
  [[nodiscard]] virtual bool changed(uint64_t handle) = 0;

 protected:
  ~IXeHpgUserPages() = default;
};

// One mapping of a VM, as vma() reports it.
struct XeHpgVmaInfo {
  uint64_t start = 0, end = 0;
  intel_mem::XeVmaKind kind = intel_mem::XeVmaKind::Object;
  uint64_t object = 0;
  uint64_t offset = 0;          // object offset; userptr: the user address of `start`
  uint16_t pat_index = 0;
  bool mapped = false;          // in the page table (false: on the scratch page until revalidate())
};

class XeHpgVms {
 public:
  // `user_pages` may be null: userptr bindings are then Unsupported.
  XeHpgVms(IntelXeHpgDevice& device, XeHpgObjects& objects, allocators::IAllocator& allocator, IXeHpgUserPages* user_pages);
  ~XeHpgVms();
  XeHpgVms(const XeHpgVms&) = delete;
  XeHpgVms& operator=(const XeHpgVms&) = delete;

  // One TLB invalidator per GT. NotReady unless the device runs; OutOfMemory.
  [[nodiscard]] XeHpgStatus start();
  // Binds still waiting fail; every VM and every pin goes (no invalidation: the device is stopping, no context runs).
  void stop();
  [[nodiscard]] bool start_worker();
  void stop_worker();

  // A new address space (xe VM_CREATE / i915 GEM_VM_CREATE): `fault_mode` is Unsupported (the family takes no recoverable page faults).
  // NotReady before start(); OutOfMemory. `*id` is never 0.
  [[nodiscard]] XeHpgStatus create_vm(bool fault_mode, uint32_t* id);
  // The VM goes: binds still waiting fail, its mappings are removed (TLBs invalidated, pins released). The caller has destroyed every
  // context that uses it. Unknown ids are ignored.
  void destroy_vm(uint32_t id);
  // The PML4 for the context descriptor and PDP0 (10.1). False for an unknown VM.
  [[nodiscard]] bool vm_root(uint32_t id, uint64_t* pml4);

  // Queues a bind of `steps` (the page-table changes of one VM_BIND or execbuffer, in order) on the bind queue `queue` (0: the VM's
  // own) after `waits`. Checked now: BadArgument for a range that is empty, not 4 KiB aligned or past 48 bits, an unknown object, a
  // range past the object's end, a local-memory object not 64 KiB aligned, a PAT index past the table of 9.5, a prefetch to local
  // memory on a part without it; Unsupported for read-only, CPU-address mirror, userptr without IXeHpgUserPages; Fault for user memory
  // that is not mapped; OutOfMemory. Then `*fence` signals once the bind is applied (failed when a step failed: nothing changed).
  [[nodiscard]] XeHpgStatus bind(uint32_t vm, uint64_t queue, ArrayView<const intel_mem::XeBindStep> steps,
                                 ArrayView<const SharedPointer<intel_mem::IntelMemDmaFence>> waits,
                                 SharedPointer<intel_mem::IntelMemDmaFence>* fence);
  // Applies the queued binds whose waits have signalled.
  void process();
  // True when no bind waits.
  bool idle();

  // Userptr mappings of the VM whose user pages changed are pinned and mapped again (before an exec). Fault when a range is no longer
  // mapped in the process (that piece stays on the scratch page, the others are done); OutOfMemory; the invalidation's status.
  [[nodiscard]] XeHpgStatus repin_userptrs(uint32_t vm);
  // Every mapping of the object in every VM put on the scratch page, then the TLBs invalidated: before the object's storage moves or
  // goes (eviction, purging). Timeout / NoWake from the invalidation (the storage must not move then).
  [[nodiscard]] XeHpgStatus unbind_object_pages(uint64_t object);
  // Maps the VM's object mappings that are on the scratch page at their object's current storage (after a move). A purged object stays
  // on the scratch page. OutOfMemory; BadArgument for an unknown VM. `*mapped` (if given): the mappings mapped again.
  [[nodiscard]] XeHpgStatus revalidate(uint32_t vm, uint32_t* mapped = nullptr);
  // MADVISE of [start, end) (17.2): every object mapping of the VM that overlaps it goes to the scratch page and the TLBs are
  // invalidated, so that the next revalidate() (before the next exec) maps it again. Userptr and null mappings stay. BadArgument for an
  // unknown VM; the invalidation's status (the mappings stay unmapped then, and what they mapped is held).
  [[nodiscard]] XeHpgStatus invalidate_range(uint32_t vm, uint64_t start, uint64_t end);
  // The object is mapped in some VM, or was unmapped and may still be in a TLB: its storage must not go yet.
  bool object_busy(uint64_t object);

  // For tests and fault reports: the mapping over `address`, and the page-table entry.
  [[nodiscard]] bool vma(uint32_t vm, uint64_t address, XeHpgVmaInfo* out);
  uint32_t vma_count(uint32_t vm);
  [[nodiscard]] bool entry(uint32_t vm, uint64_t address, uint64_t* pte);
  // TLB invalidations done (one per bind that needed it, on every GT), and pins held back by a failed invalidation.
  uint32_t tlb_invalidations() const { return __atomic_load_n(&invalidations_, __ATOMIC_RELAXED); }
  uint32_t held_pins();

 private:
  struct UserPin {
    explicit UserPin(allocators::IAllocator& a) : pages(a) {}
    ~UserPin();
    UserPin(const UserPin&) = delete;
    UserPin& operator=(const UserPin&) = delete;
    IXeHpgUserPages* source = nullptr;
    uint64_t handle = 0;
    uint64_t address = 0;           // the user address of pages[0]
    List<uint64_t> pages;           // bus addresses of the 4 KiB pages
  };
  struct Vma {
    uint64_t start = 0, end = 0;
    intel_mem::XeVmaKind kind = intel_mem::XeVmaKind::Object;
    uint64_t object = 0;
    uint64_t offset = 0;            // object offset; userptr: the user address of `start` (in the pin's range)
    uint16_t pat_index = 0;
    bool mapped = false;
    SharedPointer<UserPin> pin;
  };
  struct Pending {
    explicit Pending(allocators::IAllocator& a) : steps(a), pins(a) {}
    uint64_t queue = 0;
    List<intel_mem::XeBindStep> steps;
    List<SharedPointer<UserPin>> pins;          // one per step: the pages of a userptr map step
    SharedPointer<intel_mem::IntelMemDmaFence> wait;
    SharedPointer<intel_mem::IntelMemDmaFence> fence;
  };
  struct Vm {
    Vm(allocators::IAllocator& a, const intel_mem::IntelMemDevice& device) : ppgtt(device, a), vmas(a), pending(a) {}
    uint32_t id = 0;
    intel_mem::IntelMemPpgtt ppgtt;
    List<Vma> vmas;                             // sorted by start, not overlapping
    List<SharedPointer<Pending>> pending;       // in submission order
  };
  // What a bind took out of the page tables: released once the TLBs are clean.
  struct Retired {
    explicit Retired(allocators::IAllocator& a) : pins(a), objects(a) {}
    List<SharedPointer<UserPin>> pins;
    List<uint64_t> objects;
    bool flush = false;                         // present entries were removed or changed
  };

  Vm* find(uint32_t id);
  [[nodiscard]] XeHpgStatus check_step(const intel_mem::XeBindStep& step);
  [[nodiscard]] XeHpgStatus pin_range(uint64_t address, uint64_t bytes, SharedPointer<UserPin>* out);
  void run_ready();
  [[nodiscard]] XeHpgStatus apply(Vm& vm, Pending& p);
  [[nodiscard]] XeHpgStatus apply_step(Vm& vm, const intel_mem::XeBindStep& step, const SharedPointer<UserPin>& pin, Retired& retired);
  [[nodiscard]] XeHpgStatus prefetch(Vm& vm, const intel_mem::XeBindStep& step, Retired& retired);
  [[nodiscard]] XeHpgStatus remove_range(Vm& vm, uint64_t start, uint64_t end, Retired& retired);
  [[nodiscard]] XeHpgStatus insert_vma(Vm& vm, const Vma& v);
  [[nodiscard]] XeHpgStatus map_vma(Vm& vm, Vma& v);
  [[nodiscard]] XeHpgStatus unmap_vma(Vm& vm, Vma& v, Retired& retired);
  [[nodiscard]] XeHpgStatus unbind_object_locked(uint64_t object, Retired& retired);
  void rollback(Vm& vm, List<Vma>& saved);
  // The TLBs of every engine of every GT (9.8), then what `retired` holds is released; held instead when the invalidation fails.
  [[nodiscard]] XeHpgStatus finish(Retired& retired);
  [[nodiscard]] XeHpgStatus invalidate_all();
  void fail_pending(Vm& vm);

  IntelXeHpgDevice& device_;
  XeHpgObjects& objects_;
  allocators::IAllocator& allocator_;
  IXeHpgUserPages* user_pages_;
  kernel::Mutex mutex_;
  bool started_ = false;
  UniquePointer<intel_mem::IntelMemTlb> tlb_[2];   // primary, media
  uint32_t pat_entries_ = 0;
  Dictionary<uint32_t, SharedPointer<Vm>> vms_;
  uint32_t next_id_ = 0;
  // Held back by a failed invalidation (released by the next one that succeeds).
  List<SharedPointer<UserPin>> held_pins_;
  List<uint64_t> held_objects_;
  List<SharedPointer<Vm>> held_vms_;
  List<uint64_t> blocked_queues_;                  // run_ready()'s scratch: queues whose first bind still waits
  uint32_t invalidations_ = 0;
  // The worker: process() every kTickUs and after each bind that waits.
  kernel::Thread* worker_ = nullptr;
  kernel::Event wake_{true};
  bool stopping_ = false;
  static void worker_main(void* context);
};

}  // namespace hardware::intel_xehpg
