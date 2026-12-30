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

// The Tegra DRM device and its open files (docs/Hardware/Nvidia/Tegra.md 10.7, 10.8, 17.1, 17.2): GEM objects, the legacy channel and syncpoint
// ioctls with the host1x firewall, the new channel interface (CHANNEL_OPEN/CLOSE/MAP/UNMAP/SUBMIT, SYNCPOINT_ALLOCATE/FREE/WAIT) with the Tegra DRM
// firewall, every structure read from bytes copied out of the process.
//
//   NvTegraDrmDevice device;
//   (void)device.initialize({&host1x, &allocator, &time});
//   (void)device.add_client(client);              // an engine unit offers its class (gr2d, gr3d, VIC, ...): until then CHANNEL_OPEN is ENODEV
//   NvTegraDrmFile file(device, user_memory);     // one per open of the render node
//   const int error = file.ioctl(ioctl_nr::kChannelSubmit, argument);   // 0 or -errno; `argument` from ioctl_prepare_argument()
//
// Engines: host1x itself runs no engine. An engine unit describes its client (class, version, the classes its command streams may select, its stream-ID
// register, its power) through NvTegraEngineClient; each client gets one host1x channel, shared by every context opened on it (as the reference
// shares an engine's channel), taken at the first open.
//
// Memory (9.1): a buffer is one block of device memory. Without an IOMMU its IOVA is its bus address, which must lie inside the host1x DMA mask. With the
// shared domain (Config::shared) every GEM object is mapped there and a client attached to it (NvTegraEngineClient::shared_domain) sees the buffer at
// that address. With memory contexts (Config::contexts, Tegra186+), a CHANNEL_OPEN of an engine that can isolate contexts (INvTegraEngine::
// memory_contexts) takes the process's context device; CHANNEL_MAP then maps the buffer into that context's own domain and the channel's jobs run with
// its stream ID (10.6). A mapping (and the context) stays mapped until the last job that uses it is done.
//
// Lock order: a file's mutex -> the device's mutex -> NvTegraHost1x (its own locks). Jobs in flight keep what they read (the copied gathers, the
// buffers of their mappings, the engine's power) until their fence is done; a file reaps them on its next ioctl and waits for them when it closes.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFirewall.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_tegra {

// The calling process's memory, for the arrays and gather data the submit ioctls point at.
class INvTegraUserMemory {
 public:
  // Copies out.size() bytes from `address`; false (EFAULT) when any of them cannot be read.
  [[nodiscard]] virtual bool read(uint64_t address, ByteView out) = 0;

 protected:
  constexpr INvTegraUserMemory() = default;
  ~INvTegraUserMemory() = default;
};

// A host1x fence: syncpoint `syncpoint` reaching `threshold`.
struct NvTegraFence {
  uint32_t syncpoint = 0;
  uint32_t threshold = 0;
};
inline constexpr uint32_t kMaxInFences = 16;

// DRM syncobjs of the file (the DRM core's; CHANNEL_SUBMIT's syncobj_in and syncobj_out).
class INvTegraSyncobjs {
 public:
  // The fences syncobj `handle` holds: host1x fences are written to `out` (*count of them); a fence of another device is waited for here (up to 10 s,
  // then -ETIMEDOUT). 0, -ENOENT (no such syncobj) or -EINVAL (it holds no fence).
  [[nodiscard]] virtual int in_fences(uint32_t handle, ArrayView<NvTegraFence> out, uint32_t* count) = 0;
  [[nodiscard]] virtual bool exists(uint32_t handle) = 0;
  // Puts the job's fence in the syncobj (after the job was submitted).
  virtual void set_fence(uint32_t handle, const NvTegraFence& fence) = 0;

 protected:
  constexpr INvTegraSyncobjs() = default;
  ~INvTegraSyncobjs() = default;
};

// An engine's power, counted: a context or a job in flight holds one reference.
class INvTegraEngine {
 public:
  // 0, or the negative errno of the engine's power-up.
  [[nodiscard]] virtual int get() = 0;
  virtual void put() = 0;
  // Whether the engine (powered: get() succeeded) can run each process in its own memory context (9.1, 7.5).
  virtual bool memory_contexts() const { return false; }

 protected:
  constexpr INvTegraEngine() = default;
  ~INvTegraEngine() = default;
};

inline constexpr uint32_t kMaxClientClasses = 4;

// An engine as a client of host1x.
struct NvTegraEngineClient {
  uint32_t host1x_class = 0;                       // the class CHANNEL_OPEN and OPEN_CHANNEL name (gr2d 0x51, VIC 0x5d, ...)
  uint32_t version = 0;                            // reported by CHANNEL_OPEN (engine_version())
  uint32_t classes[kMaxClientClasses] = {};        // the classes its command streams may select (the engine's first); 0 ends the list
  uint32_t stream_id_offset = kThiStreamId0;       // HW06+: the engine register SETSTRMID writes (bytes)
  uint32_t fallback_stream_id = kStreamIdBypass;   // HW06+: the engine's own stream ID (no memory context)
  bool cache_coherent = false;                     // CHANNEL_OPEN's CACHE_COHERENT capability
  bool syncpoint_base = false;                     // legacy: the client's syncpoint has a base (HW01-05)
  bool shared_domain = false;                      // its `iommus` master is attached to the shared domain (Config::shared): it sees buffers there
  INvTegraEngine* engine = nullptr;                // null: always powered
};

// The engine versions CHANNEL_OPEN reports (1.1, 13): empty for an engine the SoC does not have.
[[nodiscard]] Optional<uint32_t> engine_version(NvTegraSoc soc, uint32_t host1x_class);

inline constexpr uint32_t kMaxLegacyRelocations = 4096;
inline constexpr uint64_t kSubmitBusyWaitUs = kDefaultJobTimeoutUs;   // how long a submit waits for room in the channel before EBUSY

class NvTegraDrmFile;

class NvTegraDrmDevice {
 public:
  struct Config {
    NvTegraHost1x* host1x = nullptr;   // started
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;   // CLOCK_MONOTONIC for SYNCPOINT_WAIT's absolute timeouts
    NvTegraIovaSpace* shared = nullptr;         // the shared domain (null: no IOMMU); outlives the device and every buffer
    NvTegraMemoryContexts* contexts = nullptr;  // Tegra186+: the context devices (null: none)
  };
  static constexpr uint32_t kMaxClients = 16;

  NvTegraDrmDevice() = default;
  ~NvTegraDrmDevice() { shutdown(); }
  NvTegraDrmDevice(const NvTegraDrmDevice&) = delete;
  NvTegraDrmDevice& operator=(const NvTegraDrmDevice&) = delete;

  [[nodiscard]] bool initialize(const Config& config);
  // Gives back the clients' channels and syncpoints. Every file must have been closed.
  void shutdown();
  // False: the table is full, the class is there already, or the description has no class.
  [[nodiscard]] bool add_client(const NvTegraEngineClient& client);
  // False while a context or a job uses it (or it is not there).
  [[nodiscard]] bool remove_client(uint32_t host1x_class);

  NvTegraHost1x& host1x() { return *config_.host1x; }
  allocators::IAllocator& allocator() { return *config_.allocator; }
  driver::ITimeSource& time() { return *config_.time; }
  const NvTegraSocInfo& soc() const { return *config_.host1x->soc(); }
  NvTegraIovaSpace* shared_domain() const { return config_.shared && config_.shared->ready() ? config_.shared : nullptr; }

 private:
  friend class NvTegraDrmFile;
  struct ClientState {
    NvTegraEngineClient client;
    uint32_t class_count = 0;
    bool used = false;
    NvTegraChannel* channel = nullptr;   // taken at the first open
    uint32_t users = 0;                  // contexts and jobs
    bool has_syncpoint = false;          // the legacy client syncpoint (GET_SYNCPT index 0)
    uint32_t syncpoint = 0;
    bool has_base = false;
    uint32_t base = 0;
    NvTegraClient firewall() const { return NvTegraClient{client.host1x_class, ArrayView<const uint32_t>(client.classes, class_count)}; }
  };
  // (the device's mutex held) Finds a client and makes sure it has its channel and, for `legacy`, its syncpoint. 0, ENODEV or EBUSY.
  [[nodiscard]] int open_client(uint32_t host1x_class, bool legacy, ClientState** out);
  void add_user(ClientState* client);
  void drop_user(ClientState* client);
  // A fake mmap offset range of `bytes` (0: the space is used up).
  uint64_t take_mmap_offset(uint64_t bytes);

  Config config_;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  ClientState clients_[kMaxClients];
  uint64_t next_mmap_offset_ = kGemMmapOffsetStart;
};

class NvTegraDrmFile {
 public:
  // `owner` names the process (its thread-group ID): the files of one process share its memory context.
  NvTegraDrmFile(NvTegraDrmDevice& device, INvTegraUserMemory& user, INvTegraSyncobjs* syncobjs = nullptr, uint64_t owner = 0);
  ~NvTegraDrmFile() { close(); }
  NvTegraDrmFile(const NvTegraDrmFile&) = delete;
  NvTegraDrmFile& operator=(const NvTegraDrmFile&) = delete;

  // One driver ioctl (`nr` relative to DRM_COMMAND_BASE) on the kernel's argument buffer (at least the structure's size, see ioctl_plan); its out
  // fields are written there. 0 or a negative errno; EINVAL for a number with no ioctl.
  [[nodiscard]] int ioctl(uint32_t nr, ByteView argument);
  // DRM_IOCTL_GEM_CLOSE (a DRM core ioctl): 0, or EINVAL for a handle the file does not have.
  [[nodiscard]] int gem_close(uint32_t handle);
  // A handle of this file for an object (PRIME import); 0 or ENOMEM.
  [[nodiscard]] int gem_open(const SharedPointer<NvTegraBuffer>& buffer, uint32_t* handle);
  // The object a handle names (null: none).
  SharedPointer<NvTegraBuffer> buffer(uint32_t handle);
  // The object mmap(offset, bytes) maps: one this file has a handle for whose fake offset is `offset` and which is at least `bytes` long (null: none).
  SharedPointer<NvTegraBuffer> mmap_buffer(uint64_t offset, uint64_t bytes);
  // Jobs submitted and not yet seen finished.
  uint32_t jobs_in_flight();
  // Waits for the file's jobs (each up to its timeout), closes its contexts, frees its syncpoints and drops its handles. Idempotent.
  void close();

 private:
  struct Handle {
    uint32_t id = 0;
    SharedPointer<NvTegraBuffer> buffer;
  };
  struct Mapping {
    uint32_t id = 0;
    SharedPointer<NvTegraBuffer> buffer;
    uint64_t iova = 0, bytes = 0;
    uint32_t flags = 0;
    SharedPointer<NvTegraContextMapping> context_mapping;   // set when the buffer is mapped into the context's memory context
  };
  struct Context {
    explicit Context(allocators::IAllocator& allocator) : mappings(allocator) {}
    uint32_t id = 0;
    NvTegraDrmDevice::ClientState* client = nullptr;
    List<Mapping> mappings;
    SharedPointer<NvTegraMemoryContextLease> memory;   // the process's memory context (CHANNEL_OPEN of an isolating engine)
  };
  struct Job {
    explicit Job(allocators::IAllocator& allocator) : buffers(allocator), context_mappings(allocator) {}
    NvTegraChannel* channel = nullptr;
    NvTegraJobHandle handle;
    uint64_t timeout_us = 0;
    driver::DmaBuffer gathers;                    // what the engine fetches (the copy the firewall checked)
    List<SharedPointer<NvTegraBuffer>> buffers;   // the buffers its relocations point into
    List<SharedPointer<NvTegraContextMapping>> context_mappings;   // and their mappings in the memory context
    SharedPointer<NvTegraMemoryContextLease> memory;               // the memory context it runs in
    NvTegraDrmDevice::ClientState* client = nullptr;
    bool powered = false;
  };

  // (the file's mutex held)
  void reap(bool wait);
  void finish(Job& job);
  Handle* find_handle(uint32_t id);
  [[nodiscard]] int add_handle(const SharedPointer<NvTegraBuffer>& buffer, uint32_t* id);
  Context* find_context(List<UniquePointer<Context>>& list, uint64_t id);
  [[nodiscard]] int open_context(List<UniquePointer<Context>>& list, uint32_t host1x_class, bool legacy, uint32_t* id);
  void close_context(Context& context);
  [[nodiscard]] int erase_context(List<UniquePointer<Context>>& list, uint64_t id);
  bool owns_syncpoint(uint32_t id);
  [[nodiscard]] int engine_get(NvTegraDrmDevice::ClientState* client);
  void engine_put(NvTegraDrmDevice::ClientState* client);
  [[nodiscard]] int copy_array(uint64_t address, uint64_t count, uint64_t element, uint64_t limit, ByteBuffer& out);
  // Pushes the job, waiting for room; the errno of a refusal.
  [[nodiscard]] int push(UniquePointer<Job>& job, const NvTegraJob& description);

  // The ioctls.
  int gem_create(ByteView a);
  int gem_mmap(ByteView a);
  int syncpt_read(ByteView a);
  int syncpt_incr(ByteView a);
  int syncpt_wait(ByteView a);
  int open_channel(ByteView a);
  int close_channel(ByteView a);
  int get_syncpt(ByteView a);
  int get_syncpt_base(ByteView a);
  int submit(ByteView a);
  int set_tiling(ByteView a);
  int get_tiling(ByteView a);
  int set_flags(ByteView a);
  int get_flags(ByteView a);
  int channel_open(ByteView a);
  int channel_close(ByteView a);
  int channel_map(ByteView a);
  int channel_unmap(ByteView a);
  int channel_submit(ByteView a);
  int syncpoint_allocate(ByteView a);
  int syncpoint_free(ByteView a);
  int syncpoint_wait(ByteView a);
  [[nodiscard]] int wait(uint32_t id, uint32_t threshold, uint64_t timeout_us, ByteView a, uint32_t value_offset);

  NvTegraDrmDevice& device_;
  INvTegraUserMemory& user_;
  INvTegraSyncobjs* syncobjs_;
  uint64_t owner_;
  kernel::Mutex mutex_;
  List<Handle> handles_;
  List<UniquePointer<Context>> legacy_contexts_;
  List<UniquePointer<Context>> contexts_;
  List<uint32_t> syncpoints_;   // SYNCPOINT_ALLOCATE's
  List<UniquePointer<Job>> jobs_;
  bool closed_ = false;
};

}  // namespace hardware::nv_tegra
