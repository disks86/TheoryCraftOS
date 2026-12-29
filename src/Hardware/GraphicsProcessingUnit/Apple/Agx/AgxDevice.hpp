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

// The asahi render node (Agx.md 14, 17): what the ioctls of 17.1 to 17.4 do on a running GPU.
//
// AgxDevice is the device-wide half. It is the GPU's listener (IAgxGpuListener): event-ring messages go to the AgxEventHandler of 14.2 to
// 14.4 (completions, faults, timeouts, GrowTVB, channel errors), a coprocessor crash fails everything and refuses further work (14.3), log
// lines go on to the owner's listener. It owns the event router, the tiler-heap buffer manager, the submit tracker (one fence per submit),
// the user-context table, the submits in flight and the queues being torn down. The order is: gpu.start() with this as its listener,
// attach(), files opened and closed, detach() (every file closed), gpu.stop().
//
// AgxFile is one open file of the render node: its VMs, buffer objects, timestamp objects, queues and sync objects, each by handle (from 1),
// and ioctl(), which decodes the argument block, checks it (17.1 to 17.4: EINVAL, ENOENT, ERANGE, ENOMEM, ENODEV, EFAULT), runs it and
// writes the out fields back. Pointers inside the block (GET_PARAMS `pointer`, VM_BIND `userptr`, SUBMIT `syncs` and `cmdbuf`) go through
// IAgxUserMemory, the caller's access to the process's memory. Closing the file (its destructor) drops everything; what submits in flight
// still use lives until they finish.
//
// SUBMIT (17.4, 10.8): the argument checks, the command buffer copied in and parsed (agx_parse_submit), the syncs read and checked (two
// waits on one timeline object are refused), the in-syncs waited for (a failed in-fence fails the submit with ECANCELED before anything
// runs), the out-syncs checked, then the commands built and queued (agx_build_submit). The out-syncs get the submit's fence, which the
// tracker signals with the first error of its commands (14.4); a submit that failed part way still signals its out-syncs once the commands
// it did queue are done.
//
// Thread-safe: any number of threads may call into files; the dispatcher calls the listener.
#pragma once
#include <stdint.h>
#include "AgxGpu.hpp"
#include "AgxObjects.hpp"
#include "AgxQueue.hpp"
#include "AgxRecovery.hpp"
#include "AgxSubmit.hpp"
#include "AgxSync.hpp"
#include "AgxUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::agx {

// The process's memory as the ioctl caller sees it. Fault for an address range that cannot be read or written.
class IAgxUserMemory {
 public:
  [[nodiscard]] virtual Status read(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual Status write(uint64_t address, ConstByteView in) = 0;

 protected:
  constexpr IAgxUserMemory() = default;
  ~IAgxUserMemory() = default;
};

// CNTPCT_EL0 (GET_TIME).
class IAgxCounter {
 public:
  virtual uint64_t ticks() const = 0;

 protected:
  constexpr IAgxCounter() = default;
  ~IAgxCounter() = default;
};

// A table of shared objects by handle (index + 1).
template <class T>
class AgxHandleTable {
 public:
  static constexpr uint32_t kMaxHandles = 1u << 20;
  explicit AgxHandleTable(allocators::IAllocator& allocator) : slots_(allocator) {}
  // OutOfMemory at kMaxHandles or when the table cannot grow.
  [[nodiscard]] Status add(const SharedPointer<T>& object, uint32_t* handle) {
    *handle = 0;
    uint64_t index = 0;
    for (; index < slots_.count(); ++index) {
      if (!slots_[index]) break;
    }
    if (index == slots_.count()) {
      if (index >= kMaxHandles || slots_.emplace_back() == nullptr) [[unlikely]] return Status::OutOfMemory;
    }
    slots_[index] = object;
    *handle = static_cast<uint32_t>(index + 1);
    return Status::Ok;
  }
  // The handle the next add() gives (under the same lock as that add()).
  uint32_t next_handle() const {
    uint64_t index = 0;
    for (; index < slots_.count(); ++index) {
      if (!slots_[index]) break;
    }
    return static_cast<uint32_t>(index + 1);
  }
  SharedPointer<T> get(uint32_t handle) const {
    const SharedPointer<T>* slot = handle != 0 ? slots_.get(handle - 1) : nullptr;
    return slot != nullptr ? *slot : SharedPointer<T>();
  }
  // Removes the entry and gives its reference to the caller (empty for an unknown handle).
  SharedPointer<T> take(uint32_t handle) {
    SharedPointer<T>* slot = handle != 0 ? slots_.get(handle - 1) : nullptr;
    if (slot == nullptr) return SharedPointer<T>();
    SharedPointer<T> out = util::move(*slot);
    *slot = SharedPointer<T>();
    return out;
  }
  uint32_t live() const {
    uint32_t n = 0;
    for (const SharedPointer<T>& slot : slots_) n += slot ? 1u : 0u;
    return n;
  }
  List<SharedPointer<T>>& slots() { return slots_; }

 private:
  List<SharedPointer<T>> slots_;
};

class AgxFile;

class AgxDevice final : public IAgxGpuListener, private IAgxRecoveryHost, private IAgxSubmitListener {
 public:
  static constexpr uint64_t kProgressTimeoutUs = 10000000;   // a submit waits this long for ring room, slots or contexts
  static constexpr uint64_t kDetachTimeoutUs = 2000000;      // detach() waits this long for the work in flight
  static constexpr uint64_t kInSyncTimeoutUs = 0;            // in-syncs are waited for without a limit (a fence is always signalled, 14.4)

  AgxDevice(allocators::IAllocator& allocator, AgxGpu& gpu, IAgxCounter& counter, IAgxGpuListener* log_listener = nullptr);
  ~AgxDevice() { detach(); }
  AgxDevice(const AgxDevice&) = delete;
  AgxDevice& operator=(const AgxDevice&) = delete;

  // After gpu.start(): the router and the event handler. `power` gives max_frequency_khz. Invalid when the GPU does not run.
  [[nodiscard]] Status attach(const AgxPowerConfig& power);
  // Before gpu.stop(), with every file closed: waits for the work in flight (kDetachTimeoutUs), fails the rest, releases everything.
  void detach();
  bool attached() const { return __atomic_load_n(&attached_, __ATOMIC_ACQUIRE); }
  // ENODEV for everything once the coprocessor crashed (14.3).
  bool refused() const;

  // IAgxGpuListener (from the dispatcher).
  void event(const AgxEventMessage& message) override;
  void log(AgxLogSource source, AgxLogLevel level, StringView context, StringView text) override;
  void crashed(ConstByteView crash_log) override;

  const AgxParamsGlobal& params() const { return params_; }
  AgxGpu& gpu() { return gpu_; }
  AgxContextTable& contexts() { return contexts_; }
  AgxEventRouter& router() { return *router_; }
  AgxBufferManager& buffer_manager() { return manager_; }
  IAgxCounter& counter() { return counter_; }
  allocators::IAllocator& allocator() { return allocator_; }
  const AgxEventHandler* event_handler() const { return handler_.has_value() ? &*handler_ : nullptr; }

  // Releases what finished submits allocated, and tears down queues no submit uses any more (from ioctl threads, never the dispatcher).
  void reap();
  uint32_t submits_in_flight() const;
  uint32_t closing_queues() const;
  uint64_t event_errors() const { return __atomic_load_n(&event_errors_, __ATOMIC_RELAXED); }

 private:
  friend class AgxFile;
  struct Host;   // IAgxSubmitHost for one submit

  // IAgxRecoveryHost
  GpuFault read_fault() override { return gpu_.read_fault(); }
  AgxFwView globals() override { return gpu_.init_data().globals(); }
  AgxFwView fw_status() override { return gpu_.init_data().fw_status(); }
  Status device_control(ConstByteView message) override { return gpu_.device_control(message); }
  // IAgxSubmitListener (router and work-queue locks held: only records)
  void finished(uint64_t submit_id, Status error) override;

  [[nodiscard]] Status kick();
  void unkick();
  void reap_works();
  // Runs a submit for `file` (the SUBMIT ioctl after its argument checks).
  [[nodiscard]] Status submit(AgxFile& file, const SharedPointer<AgxUserQueue>& queue, ConstByteView cmdbuf, ArrayView<const AgxSync> in_syncs,
                              ArrayView<const AgxSync> out_syncs);
  void queue_closed(SharedPointer<AgxUserQueue>&& queue);

  allocators::IAllocator& allocator_;
  AgxGpu& gpu_;
  IAgxCounter& counter_;
  IAgxGpuListener* log_listener_;
  AgxParamsGlobal params_;
  Optional<AgxEventRouter> router_;
  Optional<AgxEventHandler> handler_;
  AgxBufferManager manager_;
  AgxSubmitTracker tracker_{*this};
  AgxContextTable contexts_;
  bool attached_ = false;

  mutable kernel::Mutex works_lock_;   // leaf lock: taken under the router and work-queue locks (finished())
  List<UniquePointer<AgxSubmitWork>> works_;
  uint64_t next_submit_ = 1;
  mutable kernel::Mutex closing_lock_;
  List<SharedPointer<AgxUserQueue>> closing_;
  kernel::Mutex kick_lock_;
  kernel::Mutex reap_lock_;
  uint64_t event_errors_ = 0;
  uint32_t next_queue_id_ = 1;
};

class AgxFile {
 public:
  explicit AgxFile(AgxDevice& device);
  ~AgxFile();
  AgxFile(const AgxFile&) = delete;
  AgxFile& operator=(const AgxFile&) = delete;

  // One asahi ioctl: `argument` is the kernel's copy of the argument block (its size the one the number encodes); the out fields are
  // written into it on success. Invalid for an unknown number or a block of the wrong size.
  [[nodiscard]] Status ioctl(uint32_t number, ByteView argument, IAgxUserMemory& user);

  // The generic DRM ioctls the render node needs besides its own (17.1): GEM_CLOSE, the mmap lookup, the export check.
  [[nodiscard]] Status gem_close(uint32_t handle);
  // The object and the byte offset within it of a fake mmap offset (GEM_MMAP_OFFSET). NotFound when no object has that offset.
  [[nodiscard]] Status mmap_lookup(uint64_t offset, SharedPointer<AgxGemObject>* object, uint64_t* within) const;
  // dma-buf export (17.5 item 4): Invalid for a VM-private object.
  [[nodiscard]] Status export_check(uint32_t handle) const;
  AgxSyncObjects& sync_objects() { return syncs_; }
  // The objects behind ids (empty when unknown): for the mmap path and for diagnostics.
  SharedPointer<AgxUserVm> find_vm(uint32_t id) const {
    kernel::ScopedMutex guard(lock_);
    return vms_.get(id);
  }
  SharedPointer<AgxUserQueue> find_queue(uint32_t id) const {
    kernel::ScopedMutex guard(lock_);
    return queues_.get(id);
  }
  // A (handle, offset) timestamp of a command: the firmware address and a reference for the submit (17.3, 17.4).
  [[nodiscard]] Status timestamp(uint32_t handle, uint32_t offset, uint64_t* address, SharedPointer<AgxTimestampObject>* keep);

  static constexpr uint32_t kMmapShift = 40;   // the fake offset of object h is h << 40 (objects up to 1 TiB)

 private:
  friend class AgxDevice;
  [[nodiscard]] Status get_params(ByteView block, IAgxUserMemory& user);
  [[nodiscard]] Status get_time(ByteView block);
  [[nodiscard]] Status vm_create(ByteView block);
  [[nodiscard]] Status vm_destroy(ByteView block);
  [[nodiscard]] Status vm_bind(ByteView block, IAgxUserMemory& user);
  [[nodiscard]] Status gem_create(ByteView block);
  [[nodiscard]] Status gem_mmap_offset(ByteView block);
  [[nodiscard]] Status gem_bind_object(ByteView block);
  [[nodiscard]] Status queue_create(ByteView block);
  [[nodiscard]] Status queue_destroy(ByteView block);
  [[nodiscard]] Status submit(ByteView block, IAgxUserMemory& user);

  AgxDevice& device_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;   // the tables
  AgxHandleTable<AgxUserVm> vms_;
  AgxHandleTable<AgxGemObject> gems_;
  AgxHandleTable<AgxTimestampObject> objects_;
  AgxHandleTable<AgxUserQueue> queues_;
  AgxSyncObjects syncs_;
};

}  // namespace hardware::agx
