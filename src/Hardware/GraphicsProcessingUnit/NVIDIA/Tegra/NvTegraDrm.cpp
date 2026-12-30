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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDrm.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_tegra {

namespace {

namespace E = uapi_err;

struct VersionEntry {
  NvTegraSoc soc;
  uint32_t host1x_class;
  uint32_t version;
};

// 1.1 ("version" column) and 13 (NVENC 0x21/0x18/0x19/0x23; OFA, NVJPG1 and the second NVJPG of Tegra234).
constexpr VersionEntry kVersions[] = {
    {NvTegraSoc::Tegra20, host1x_class::kGr2d, 0x20},    {NvTegraSoc::Tegra20, host1x_class::kGr3d, 0x20},
    {NvTegraSoc::Tegra30, host1x_class::kGr2d, 0x30},    {NvTegraSoc::Tegra30, host1x_class::kGr3d, 0x30},
    {NvTegraSoc::Tegra114, host1x_class::kGr2d, 0x35},   {NvTegraSoc::Tegra114, host1x_class::kGr3d, 0x35},
    {NvTegraSoc::Tegra124, host1x_class::kVic, 0x40},    {NvTegraSoc::Tegra132, host1x_class::kVic, 0x40},
    {NvTegraSoc::Tegra210, host1x_class::kVic, 0x21},    {NvTegraSoc::Tegra210, host1x_class::kNvDec, 0x21},
    {NvTegraSoc::Tegra210, host1x_class::kNvJpg, 0x21},  {NvTegraSoc::Tegra210, host1x_class::kNvEnc, 0x21},
    {NvTegraSoc::Tegra186, host1x_class::kVic, 0x18},    {NvTegraSoc::Tegra186, host1x_class::kNvDec, 0x18},
    {NvTegraSoc::Tegra186, host1x_class::kNvEnc, 0x18},  {NvTegraSoc::Tegra194, host1x_class::kVic, 0x19},
    {NvTegraSoc::Tegra194, host1x_class::kNvDec, 0x19},  {NvTegraSoc::Tegra194, host1x_class::kNvEnc, 0x19},
    {NvTegraSoc::Tegra234, host1x_class::kVic, 0x23},    {NvTegraSoc::Tegra234, host1x_class::kNvDec, 0x23},
    {NvTegraSoc::Tegra234, host1x_class::kNvEnc, 0x23},  {NvTegraSoc::Tegra234, host1x_class::kOfa, 0x23},
    {NvTegraSoc::Tegra234, host1x_class::kNvJpg, 0x23},  {NvTegraSoc::Tegra234, host1x_class::kNvJpg1, 0x23},
    {NvTegraSoc::Tegra264, host1x_class::kVic, 0x264},
};

// The lowest id from 1 that no element of `list` (read through `id_of`) uses: the ids DRM's idr and xarray allocators hand out.
template <class ListT, class IdOf>
uint32_t lowest_free_id(const ListT& list, IdOf&& id_of) {
  uint32_t id = 1;
  for (;;) {
    bool used = false;
    for (uint64_t i = 0; i < list.count(); ++i) used |= id_of(list[i]) == id;
    if (!used) return id;
    ++id;
  }
}

driver::DmaZone gather_zone(const NvTegraSocInfo& soc) { return soc.wide() ? driver::DmaZone::Anywhere : driver::DmaZone::Below4G; }
driver::DmaZone buffer_zone(const NvTegraSocInfo& soc) { return soc.dma_bits <= 32 || !soc.wide() ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere; }

int submit_errno(NvTegraSubmitError error) {
  switch (error) {
    case NvTegraSubmitError::None: return 0;
    case NvTegraSubmitError::SyncpointLocked: return E::kEperm;   // (host1x_cdma_begin)
    case NvTegraSubmitError::Busy:
    case NvTegraSubmitError::Stopped: return E::kEbusy;
    case NvTegraSubmitError::BadJob:
    case NvTegraSubmitError::GatherAddress: return E::kEinval;
  }
  return E::kEinval;
}

}  // namespace

Optional<uint32_t> engine_version(NvTegraSoc soc, uint32_t host1x_class) {
  for (const VersionEntry& entry : kVersions) {
    if (entry.soc == soc && entry.host1x_class == host1x_class) return entry.version;
  }
  return Optional<uint32_t>();
}

// ---------------------------------------------------------------------------------------------------------------------------------- the device

bool NvTegraDrmDevice::initialize(const Config& config) {
  if (!config.host1x || !config.allocator || !config.time || !config.host1x->started()) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  config_ = config;
  for (ClientState& client : clients_) client = ClientState{};
  next_mmap_offset_ = kGemMmapOffsetStart;
  initialized_ = true;
  return true;
}

void NvTegraDrmDevice::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) return;
  for (ClientState& client : clients_) {
    if (!client.used) continue;
    if (client.channel) config_.host1x->release_channel(client.channel);
    if (client.has_base) config_.host1x->free_syncpoint_base(client.base);
    if (client.has_syncpoint) config_.host1x->free_syncpoint(client.syncpoint);
    client = ClientState{};
  }
  initialized_ = false;
}

bool NvTegraDrmDevice::add_client(const NvTegraEngineClient& description) {
  if (description.host1x_class == 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  if (!initialized_) [[unlikely]] return false;
  ClientState* free_slot = nullptr;
  for (ClientState& client : clients_) {
    if (client.used && client.client.host1x_class == description.host1x_class) [[unlikely]] return false;
    if (!client.used && !free_slot) free_slot = &client;
  }
  if (!free_slot) [[unlikely]] return false;
  *free_slot = ClientState{};
  free_slot->client = description;
  // The class list: the engine's own class first, then the others given, up to the first 0.
  free_slot->client.classes[0] = description.host1x_class;
  uint32_t count = 1;
  for (uint32_t i = 0; i < kMaxClientClasses; ++i) {
    const uint32_t cls = description.classes[i];
    if (cls == 0) break;
    if (cls == description.host1x_class || count == kMaxClientClasses) continue;
    free_slot->client.classes[count++] = cls;
  }
  free_slot->class_count = count;
  free_slot->used = true;
  return true;
}

bool NvTegraDrmDevice::remove_client(uint32_t host1x_class) {
  kernel::ScopedMutex guard(mutex_);
  for (ClientState& client : clients_) {
    if (!client.used || client.client.host1x_class != host1x_class) continue;
    if (client.users != 0) return false;
    if (client.channel) config_.host1x->release_channel(client.channel);
    if (client.has_base) config_.host1x->free_syncpoint_base(client.base);
    if (client.has_syncpoint) config_.host1x->free_syncpoint(client.syncpoint);
    client = ClientState{};
    return true;
  }
  return false;
}

int NvTegraDrmDevice::open_client(uint32_t host1x_class, bool legacy, ClientState** out) {
  *out = nullptr;
  if (!initialized_) [[unlikely]] return E::kEnodev;
  ClientState* found = nullptr;
  for (ClientState& client : clients_) {
    if (client.used && client.client.host1x_class == host1x_class) found = &client;
  }
  if (!found) return E::kEnodev;
  if (!found->channel) {
    found->channel = config_.host1x->acquire_channel();
    if (!found->channel) [[unlikely]] return E::kEbusy;
  }
  if (legacy && !found->has_syncpoint) {
    const Optional<uint32_t> id = config_.host1x->allocate_syncpoint();
    if (!id.has_value()) [[unlikely]] return E::kEbusy;
    found->syncpoint = *id;
    found->has_syncpoint = true;
    if (found->client.syncpoint_base && !soc().wide()) {
      const Optional<uint32_t> base = config_.host1x->allocate_syncpoint_base();
      if (base.has_value()) {
        found->base = *base;
        found->has_base = true;
      }
    }
  }
  *out = found;
  return 0;
}

void NvTegraDrmDevice::add_user(ClientState* client) {
  kernel::ScopedMutex guard(mutex_);
  ++client->users;
}

void NvTegraDrmDevice::drop_user(ClientState* client) {
  kernel::ScopedMutex guard(mutex_);
  if (client->users != 0) --client->users;
}

uint64_t NvTegraDrmDevice::take_mmap_offset(uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  const uint64_t offset = next_mmap_offset_;
  if (bytes > kGemMmapOffsetEnd - offset) [[unlikely]] return 0;
  next_mmap_offset_ += bytes;
  return offset;
}

// ---------------------------------------------------------------------------------------------------------------------------------- a file

NvTegraDrmFile::NvTegraDrmFile(NvTegraDrmDevice& device, INvTegraUserMemory& user, INvTegraSyncobjs* syncobjs, uint64_t owner)
    : device_(device), user_(user), syncobjs_(syncobjs), owner_(owner), handles_(device.allocator()), legacy_contexts_(device.allocator()), contexts_(device.allocator()),
      syncpoints_(device.allocator()), jobs_(device.allocator()) {}

int NvTegraDrmFile::ioctl(uint32_t nr, ByteView a) {
  const NvTegraIoctl* ioctl = find_ioctl(nr);
  if (!ioctl) [[unlikely]] return E::kEinval;
  if (a.size() < ioctl->size) [[unlikely]] return E::kEinval;
  // The waits run without the file's lock (they touch no file state but the syncpoint check).
  if (nr == ioctl_nr::kSyncptWait) return syncpt_wait(a);
  if (nr == ioctl_nr::kSyncpointWait) return syncpoint_wait(a);
  kernel::ScopedMutex guard(mutex_);
  if (closed_) [[unlikely]] return E::kEnodev;
  reap(false);
  switch (nr) {
    case ioctl_nr::kGemCreate: return gem_create(a);
    case ioctl_nr::kGemMmap: return gem_mmap(a);
    case ioctl_nr::kSyncptRead: return syncpt_read(a);
    case ioctl_nr::kSyncptIncr: return syncpt_incr(a);
    case ioctl_nr::kOpenChannel: return open_channel(a);
    case ioctl_nr::kCloseChannel: return close_channel(a);
    case ioctl_nr::kGetSyncpt: return get_syncpt(a);
    case ioctl_nr::kSubmit: return submit(a);
    case ioctl_nr::kGetSyncptBase: return get_syncpt_base(a);
    case ioctl_nr::kGemSetTiling: return set_tiling(a);
    case ioctl_nr::kGemGetTiling: return get_tiling(a);
    case ioctl_nr::kGemSetFlags: return set_flags(a);
    case ioctl_nr::kGemGetFlags: return get_flags(a);
    case ioctl_nr::kChannelOpen: return channel_open(a);
    case ioctl_nr::kChannelClose: return channel_close(a);
    case ioctl_nr::kChannelMap: return channel_map(a);
    case ioctl_nr::kChannelUnmap: return channel_unmap(a);
    case ioctl_nr::kChannelSubmit: return channel_submit(a);
    case ioctl_nr::kSyncpointAllocate: return syncpoint_allocate(a);
    case ioctl_nr::kSyncpointFree: return syncpoint_free(a);
    default: return E::kEinval;
  }
}

// --- handles

NvTegraDrmFile::Handle* NvTegraDrmFile::find_handle(uint32_t id) {
  if (id == 0) return nullptr;
  for (Handle& handle : handles_) {
    if (handle.id == id) return &handle;
  }
  return nullptr;
}

int NvTegraDrmFile::add_handle(const SharedPointer<NvTegraBuffer>& buffer, uint32_t* id) {
  Handle handle;
  handle.id = lowest_free_id(handles_, [](const Handle& h) { return h.id; });
  handle.buffer = buffer;
  if (!handles_.push_back(handle)) [[unlikely]] return E::kEnomem;
  *id = handle.id;
  return 0;
}

int NvTegraDrmFile::gem_close(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  for (uint64_t i = 0; i < handles_.count(); ++i) {
    if (handles_[i].id != handle) continue;
    (void)handles_.remove_at(i);
    return 0;
  }
  return E::kEinval;
}

int NvTegraDrmFile::gem_open(const SharedPointer<NvTegraBuffer>& buffer, uint32_t* handle) {
  if (!buffer) [[unlikely]] return E::kEinval;
  kernel::ScopedMutex guard(mutex_);
  if (closed_) [[unlikely]] return E::kEnodev;
  return add_handle(buffer, handle);
}

SharedPointer<NvTegraBuffer> NvTegraDrmFile::buffer(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  Handle* handle = find_handle(id);
  return handle ? handle->buffer : SharedPointer<NvTegraBuffer>();
}

SharedPointer<NvTegraBuffer> NvTegraDrmFile::mmap_buffer(uint64_t offset, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  for (Handle& handle : handles_) {
    if (handle.buffer->mmap_offset() == offset && bytes != 0 && bytes <= handle.buffer->size()) return handle.buffer;
  }
  return SharedPointer<NvTegraBuffer>();
}

int NvTegraDrmFile::gem_create(ByteView a) {
  const uint64_t size = uapi_get64(a, gem_create::kSizeField);
  const uint32_t flags = uapi_get32(a, gem_create::kFlags);
  if (size == 0 || size > ~uint64_t{0} - (kGemPageBytes - 1)) [[unlikely]] return E::kEinval;
  const uint64_t rounded = (size + kGemPageBytes - 1) & ~(kGemPageBytes - 1);
  const uint64_t offset = device_.take_mmap_offset(rounded);
  if (offset == 0) [[unlikely]] return E::kEnomem;
  SharedPointer<NvTegraBuffer> buffer = SharedPointer<NvTegraBuffer>::make(device_.allocator());
  if (!buffer || !buffer->create(device_.allocator(), rounded, buffer_zone(device_.soc()), offset, device_.shared_domain())) [[unlikely]] return E::kEnomem;
  // TILED selects the Tegra 2/3/4 tiled layout, BOTTOM_UP the flag GET_FLAGS reports; the reference ignores the other bits.
  if (flags & kGemCreateTiled) {
    NvTegraTiling tiling;
    tiling.mode = NvTegraTilingMode::Tiled;
    buffer->set_tiling(tiling);
  }
  if (flags & kGemCreateBottomUp) buffer->set_flags(kGemBottomUp);
  uint32_t handle = 0;
  const int error = add_handle(buffer, &handle);
  if (error != 0) [[unlikely]] return error;
  uapi_put32(a, gem_create::kHandle, handle);
  return 0;
}

int NvTegraDrmFile::gem_mmap(ByteView a) {
  Handle* handle = find_handle(uapi_get32(a, gem_mmap::kHandle));
  if (!handle) [[unlikely]] return E::kEinval;
  uapi_put64(a, gem_mmap::kOffset, handle->buffer->mmap_offset());
  return 0;
}

int NvTegraDrmFile::set_tiling(ByteView a) {
  const Optional<NvTegraTiling> tiling = tiling_of_mode(uapi_get32(a, gem_tiling::kMode), uapi_get32(a, gem_tiling::kValue));
  if (!tiling.has_value()) [[unlikely]] return E::kEinval;
  Handle* handle = find_handle(uapi_get32(a, gem_tiling::kHandle));
  if (!handle) [[unlikely]] return E::kEnoent;
  handle->buffer->set_tiling(*tiling);
  return 0;
}

int NvTegraDrmFile::get_tiling(ByteView a) {
  Handle* handle = find_handle(uapi_get32(a, gem_tiling::kHandle));
  if (!handle) [[unlikely]] return E::kEnoent;
  const NvTegraTiling tiling = handle->buffer->tiling();
  uapi_put32(a, gem_tiling::kMode, static_cast<uint32_t>(tiling.mode));
  uapi_put32(a, gem_tiling::kValue, tiling.value);
  return 0;
}

int NvTegraDrmFile::set_flags(ByteView a) {
  const uint32_t flags = uapi_get32(a, gem_flags::kFlags);
  if (flags & ~kGemBottomUp) [[unlikely]] return E::kEinval;
  Handle* handle = find_handle(uapi_get32(a, gem_flags::kHandle));
  if (!handle) [[unlikely]] return E::kEnoent;
  handle->buffer->set_flags(flags);
  return 0;
}

int NvTegraDrmFile::get_flags(ByteView a) {
  Handle* handle = find_handle(uapi_get32(a, gem_flags::kHandle));
  if (!handle) [[unlikely]] return E::kEnoent;
  uapi_put32(a, gem_flags::kFlags, handle->buffer->flags());
  return 0;
}

// --- syncpoints

bool NvTegraDrmFile::owns_syncpoint(uint32_t id) {
  for (const uint32_t own : syncpoints_) {
    if (own == id) return true;
  }
  for (const UniquePointer<Context>& context : legacy_contexts_) {
    if (context->client->has_syncpoint && context->client->syncpoint == id) return true;
  }
  return false;
}

int NvTegraDrmFile::syncpt_read(ByteView a) {
  const uint32_t id = uapi_get32(a, syncpt_read::kId);
  NvTegraSyncpoints& syncpoints = device_.host1x().syncpoints();
  if (!syncpoints.owns(id)) [[unlikely]] return E::kEinval;
  uapi_put32(a, syncpt_read::kValue, syncpoints.read(id));
  return 0;
}

int NvTegraDrmFile::syncpt_incr(ByteView a) {
  // Only a syncpoint of this file's contexts or allocations: a process cannot complete another's work (status file).
  const uint32_t id = uapi_get32(a, syncpt_incr::kId);
  if (!owns_syncpoint(id) || !device_.host1x().syncpoints().allocated(id)) [[unlikely]] return E::kEinval;
  device_.host1x().syncpoints().cpu_increment(id);
  return 0;
}

int NvTegraDrmFile::wait(uint32_t id, uint32_t threshold, uint64_t timeout_us, ByteView a, uint32_t value_offset) {
  NvTegraHost1x& host1x = device_.host1x();
  if (!host1x.syncpoints().owns(id)) [[unlikely]] return E::kEinval;
  uint32_t value = 0;
  const driver::FenceStatus status = host1x.wait_syncpoint(id, threshold, timeout_us, &value);
  uapi_put32(a, value_offset, value);
  if (status == driver::FenceStatus::Done) return 0;
  if (status == driver::FenceStatus::TimedOut) return E::kEagain;
  return E::kEinval;
}

int NvTegraDrmFile::syncpt_wait(ByteView a) {
  const uint32_t timeout_ms = uapi_get32(a, syncpt_wait::kTimeout);
  const uint64_t timeout_us = timeout_ms == kSyncptWaitInfinite ? ~uint64_t{0} : uint64_t{timeout_ms} * 1000;
  return wait(uapi_get32(a, syncpt_wait::kId), uapi_get32(a, syncpt_wait::kThresh), timeout_us, a, syncpt_wait::kValue);
}

int NvTegraDrmFile::syncpoint_wait(ByteView a) {
  if (uapi_get32(a, syncpoint_wait::kPadding) != 0) [[unlikely]] return E::kEinval;
  // The timeout is an absolute CLOCK_MONOTONIC time; one in the past (or 0) checks once.
  const int64_t deadline_ns = static_cast<int64_t>(uapi_get64(a, syncpoint_wait::kTimeoutNs));
  const uint64_t now_us = device_.time().now_us();
  uint64_t timeout_us = 0;
  if (deadline_ns > 0) {
    const uint64_t deadline_us = (static_cast<uint64_t>(deadline_ns) + 999) / 1000;
    timeout_us = deadline_us > now_us ? deadline_us - now_us : 0;
  }
  return wait(uapi_get32(a, syncpoint_wait::kId), uapi_get32(a, syncpoint_wait::kThreshold), timeout_us, a, syncpoint_wait::kValue);
}

int NvTegraDrmFile::syncpoint_allocate(ByteView a) {
  if (uapi_get32(a, syncpoint_allocate::kId) != 0) [[unlikely]] return E::kEinval;
  if (!syncpoints_.reserve(syncpoints_.count() + 1)) [[unlikely]] return E::kEnomem;
  const Optional<uint32_t> id = device_.host1x().allocate_syncpoint();
  if (!id.has_value()) [[unlikely]] return E::kEbusy;
  (void)syncpoints_.push_back(*id);   // (room reserved above)
  uapi_put32(a, syncpoint_allocate::kId, *id);
  return 0;
}

int NvTegraDrmFile::syncpoint_free(ByteView a) {
  const uint32_t id = uapi_get32(a, syncpoint_free::kId);
  for (uint64_t i = 0; i < syncpoints_.count(); ++i) {
    if (syncpoints_[i] != id) continue;
    // The file's jobs on it finish first (each up to its timeout), so the number is not handed out while the hardware still counts it.
    const bool pump = device_.host1x().needs_pump();
    for (uint64_t j = 0; j < jobs_.count();) {
      Job& job = *jobs_[j];
      if (job.handle.syncpoint != id) {
        ++j;
        continue;
      }
      (void)job.channel->wait(job.handle, job.timeout_us + 1'000'000, pump);
      finish(job);
      (void)jobs_.remove_at(j);
    }
    (void)syncpoints_.remove_at(i);
    device_.host1x().free_syncpoint(id);
    return 0;
  }
  return E::kEinval;
}

// --- contexts

int NvTegraDrmFile::engine_get(NvTegraDrmDevice::ClientState* client) {
  device_.add_user(client);
  INvTegraEngine* engine = client->client.engine;
  const int error = engine ? engine->get() : 0;
  if (error != 0) [[unlikely]] device_.drop_user(client);
  return error;
}

void NvTegraDrmFile::engine_put(NvTegraDrmDevice::ClientState* client) {
  INvTegraEngine* engine = client->client.engine;
  if (engine) engine->put();
  device_.drop_user(client);
}

NvTegraDrmFile::Context* NvTegraDrmFile::find_context(List<UniquePointer<Context>>& list, uint64_t id) {
  if (id == 0 || id > 0xFFFFFFFFu) return nullptr;
  for (UniquePointer<Context>& context : list) {
    if (context->id == id) return context.get();
  }
  return nullptr;
}

int NvTegraDrmFile::open_context(List<UniquePointer<Context>>& list, uint32_t host1x_class, bool legacy, uint32_t* id) {
  NvTegraDrmDevice::ClientState* client = nullptr;
  {
    kernel::ScopedMutex guard(device_.mutex_);
    const int error = device_.open_client(host1x_class, legacy, &client);
    if (error != 0) return error;
  }
  UniquePointer<Context> context = UniquePointer<Context>::make(device_.allocator(), device_.allocator());
  if (!context || !list.reserve(list.count() + 1)) [[unlikely]] return E::kEnomem;
  const int error = engine_get(client);
  if (error != 0) [[unlikely]] return error;
  context->id = lowest_free_id(list, [](const UniquePointer<Context>& c) { return c->id; });
  context->client = client;
  *id = context->id;
  (void)list.push_back(static_cast<UniquePointer<Context>&&>(context));   // (room reserved above)
  return 0;
}

void NvTegraDrmFile::close_context(Context& context) {
  context.mappings.clear();   // (a job still using one of their buffers keeps it, and its mapping)
  context.memory = SharedPointer<NvTegraMemoryContextLease>();
  engine_put(context.client);
}

int NvTegraDrmFile::erase_context(List<UniquePointer<Context>>& list, uint64_t id) {
  for (uint64_t i = 0; i < list.count(); ++i) {
    if (list[i]->id != id) continue;
    close_context(*list[i]);
    (void)list.remove_at(i);
    return 0;
  }
  return E::kEinval;
}

int NvTegraDrmFile::open_channel(ByteView a) {
  uint32_t id = 0;
  const int error = open_context(legacy_contexts_, uapi_get32(a, open_channel::kClient), true, &id);
  if (error != 0) return error;
  uapi_put64(a, open_channel::kContext, id);
  return 0;
}

int NvTegraDrmFile::close_channel(ByteView a) { return erase_context(legacy_contexts_, uapi_get64(a, close_channel::kContext)); }

int NvTegraDrmFile::get_syncpt(ByteView a) {
  Context* context = find_context(legacy_contexts_, uapi_get64(a, get_syncpt::kContext));
  if (!context) [[unlikely]] return E::kEnodev;
  if (uapi_get32(a, get_syncpt::kIndex) >= 1 || !context->client->has_syncpoint) [[unlikely]] return E::kEinval;   // one syncpoint per client
  uapi_put32(a, get_syncpt::kId, context->client->syncpoint);
  return 0;
}

int NvTegraDrmFile::get_syncpt_base(ByteView a) {
  Context* context = find_context(legacy_contexts_, uapi_get64(a, get_syncpt_base::kContext));
  if (!context) [[unlikely]] return E::kEnodev;
  if (uapi_get32(a, get_syncpt_base::kSyncpt) >= 1 || !context->client->has_syncpoint) [[unlikely]] return E::kEinval;
  if (!context->client->has_base) [[unlikely]] return E::kEnxio;
  uapi_put32(a, get_syncpt_base::kId, context->client->base);
  return 0;
}

int NvTegraDrmFile::channel_open(ByteView a) {
  if (uapi_get32(a, channel_open::kFlags) != 0) [[unlikely]] return E::kEinval;
  uint32_t id = 0;
  int error = open_context(contexts_, uapi_get32(a, channel_open::kHost1xClass), false, &id);
  if (error != 0) return error;
  Context* context = find_context(contexts_, id);
  const NvTegraEngineClient& client = context->client->client;
  // 9.1: on Tegra186+ an engine that isolates contexts runs this process in its memory context (the engine is powered now, so it knows whether it can).
  NvTegraMemoryContexts* pool = device_.config_.contexts;
  if (pool && device_.soc().wide() && client.engine && client.engine->memory_contexts()) {
    error = pool->acquire(owner_, &context->memory);
    if (error != 0) [[unlikely]] {
      (void)erase_context(contexts_, id);
      return error;
    }
  }
  uapi_put32(a, channel_open::kContext, id);
  uapi_put32(a, channel_open::kVersion, client.version);
  uapi_put32(a, channel_open::kCapabilities, client.cache_coherent ? kChannelCapCacheCoherent : 0);
  return 0;
}

int NvTegraDrmFile::channel_close(ByteView a) { return erase_context(contexts_, uapi_get32(a, channel_close::kContext)); }

int NvTegraDrmFile::channel_map(ByteView a) {
  const uint32_t flags = uapi_get32(a, channel_map::kFlags);
  if (flags & ~kChannelMapReadWrite) [[unlikely]] return E::kEinval;
  Context* context = find_context(contexts_, uapi_get32(a, channel_map::kContext));
  if (!context) [[unlikely]] return E::kEinval;
  Handle* handle = find_handle(uapi_get32(a, channel_map::kHandle));
  if (!handle) [[unlikely]] return E::kEinval;
  if ((flags & kChannelMapReadWrite) == 0) [[unlikely]] return E::kEinval;   // neither read nor write
  Mapping mapping;
  mapping.id = lowest_free_id(context->mappings, [](const Mapping& m) { return m.id; });
  mapping.buffer = handle->buffer;
  mapping.bytes = handle->buffer->size();
  mapping.flags = flags;
  if (context->memory) {
    // The process's memory context (9.1): the buffer gets its own mapping in the context's domain, readable and writable as the flags say.
    SharedPointer<NvTegraContextMapping> mapped = SharedPointer<NvTegraContextMapping>::make(device_.allocator());
    if (!mapped) [[unlikely]] return E::kEnomem;
    mapped->lease = context->memory;
    const uint32_t access = ((flags & kChannelMapRead) ? kIommuRead : 0u) | ((flags & kChannelMapWrite) ? kIommuWrite : 0u);
    if (!mapped->mapping.map(context->memory->context().range(), handle->buffer->bus(), mapping.bytes, access)) [[unlikely]] return E::kEnomem;
    mapping.iova = mapped->mapping.iova();
    mapping.context_mapping = static_cast<SharedPointer<NvTegraContextMapping>&&>(mapped);
  } else {
    // The shared domain, or no IOMMU: the bus address, which must lie inside the host1x DMA mask (9.1).
    mapping.iova = handle->buffer->device_address(context->client->client.shared_domain);
    const uint32_t bits = device_.soc().dma_bits;
    if (bits < 64 && (mapping.iova >> bits != 0 || (mapping.iova + mapping.bytes - 1) >> bits != 0)) [[unlikely]] return E::kEnomem;
  }
  if (!context->mappings.push_back(mapping)) [[unlikely]] return E::kEnomem;
  uapi_put32(a, channel_map::kMapping, mapping.id);
  return 0;
}

int NvTegraDrmFile::channel_unmap(ByteView a) {
  Context* context = find_context(contexts_, uapi_get32(a, channel_unmap::kContext));
  if (!context) [[unlikely]] return E::kEinval;
  const uint32_t id = uapi_get32(a, channel_unmap::kMapping);
  for (uint64_t i = 0; i < context->mappings.count(); ++i) {
    if (context->mappings[i].id != id) continue;
    (void)context->mappings.remove_at(i);
    return 0;
  }
  return E::kEinval;
}

// --- submission

int NvTegraDrmFile::copy_array(uint64_t address, uint64_t count, uint64_t element, uint64_t limit, ByteBuffer& out) {
  uint64_t bytes = 0;
  if (__builtin_mul_overflow(count, element, &bytes)) [[unlikely]] return E::kEinval;
  if (bytes > limit) [[unlikely]] return E::kE2big;
  out.clear();
  if (bytes == 0) return 0;
  if (!out.put_zeros(bytes)) [[unlikely]] return E::kEnomem;
  if (!user_.read(address, out.writable_view())) [[unlikely]] return E::kEfault;
  return 0;
}

int NvTegraDrmFile::push(UniquePointer<Job>& job, const NvTegraJob& description) {
  NvTegraHost1x& host1x = device_.host1x();
  if (!jobs_.reserve(jobs_.count() + 1)) [[unlikely]] return E::kEnomem;   // (so the record cannot fail once the job is on the hardware)
  job->gathers.clean();
  uint64_t waited = 0;
  for (;;) {
    const NvTegraSubmitError error = job->channel->submit(description, &job->handle);
    if (error != NvTegraSubmitError::Busy) {
      if (error != NvTegraSubmitError::None) [[unlikely]] return submit_errno(error);
      break;
    }
    // The push buffer or the queue is full: wait for jobs ahead to finish (or time out and be recovered).
    if (waited >= kSubmitBusyWaitUs) [[unlikely]] return E::kEbusy;
    if (host1x.needs_pump()) host1x.poll();
    device_.time().delay_us(1000);
    waited += 1000;
  }
  job->timeout_us = description.timeout_us;
  (void)jobs_.push_back(static_cast<UniquePointer<Job>&&>(job));   // (room reserved above)
  return 0;
}

int NvTegraDrmFile::submit(ByteView a) {
  Context* context = find_context(legacy_contexts_, uapi_get64(a, submit::kContext));
  if (!context) [[unlikely]] return E::kEnodev;
  if (uapi_get32(a, submit::kNumSyncpts) != 1) [[unlikely]] return E::kEinval;
  if (uapi_get32(a, submit::kNumWaitchks) != 0) [[unlikely]] return E::kEinval;   // (the reference supports none)
  const uint32_t num_cmdbufs = uapi_get32(a, submit::kNumCmdbufs), num_relocs = uapi_get32(a, submit::kNumRelocs);
  if (num_cmdbufs > kMaxJobCommands || num_relocs > kMaxLegacyRelocations) [[unlikely]] return E::kEinval;
  NvTegraDrmDevice::ClientState* client = context->client;
  allocators::IAllocator& allocator = device_.allocator();

  struct Cmdbuf {
    SharedPointer<NvTegraBuffer> buffer;
    uint32_t handle = 0, offset = 0, words = 0;
  };
  List<Cmdbuf> cmdbufs(allocator);
  ByteBuffer bytes(allocator);
  int error = copy_array(uapi_get64(a, submit::kCmdbufs), num_cmdbufs, submit_cmdbuf::kSize, ~uint64_t{0}, bytes);
  if (error != 0) [[unlikely]] return error;
  uint64_t total_words = 0;
  for (uint32_t i = 0; i < num_cmdbufs; ++i) {
    const ConstByteView e = bytes.view().subview(uint64_t{i} * submit_cmdbuf::kSize, submit_cmdbuf::kSize);
    Cmdbuf cmdbuf;
    cmdbuf.handle = uapi_get32(e, submit_cmdbuf::kHandle);
    cmdbuf.offset = uapi_get32(e, submit_cmdbuf::kOffset);
    cmdbuf.words = uapi_get32(e, submit_cmdbuf::kWords);
    if (cmdbuf.words > kMaxGatherWords) [[unlikely]] return E::kEinval;
    Handle* handle = find_handle(cmdbuf.handle);
    if (!handle) [[unlikely]] return E::kEnoent;
    const uint64_t end = uint64_t{cmdbuf.offset} + uint64_t{cmdbuf.words} * 4;
    if ((end & 3) != 0 || end > handle->buffer->size()) [[unlikely]] return E::kEinval;
    if (cmdbuf.words == 0) [[unlikely]] return E::kEinval;   // (a gather of nothing: refused, status file)
    cmdbuf.buffer = handle->buffer;
    total_words += cmdbuf.words;
    if (!cmdbufs.push_back(cmdbuf)) [[unlikely]] return E::kEnomem;
  }
  if (num_cmdbufs == 0) [[unlikely]] return E::kEinval;

  struct Reloc {
    uint32_t cmdbuf_handle = 0, cmdbuf_offset = 0, shift = 0;
    uint64_t address = 0;
  };
  List<Reloc> relocs(allocator);
  List<SharedPointer<NvTegraBuffer>> targets(allocator);
  error = copy_array(uapi_get64(a, submit::kRelocs), num_relocs, submit_reloc::kSize, ~uint64_t{0}, bytes);
  if (error != 0) [[unlikely]] return error;
  for (uint32_t i = 0; i < num_relocs; ++i) {
    const ConstByteView e = bytes.view().subview(uint64_t{i} * submit_reloc::kSize, submit_reloc::kSize);
    Reloc reloc;
    reloc.cmdbuf_handle = uapi_get32(e, submit_reloc::kCmdbufHandle);
    reloc.cmdbuf_offset = uapi_get32(e, submit_reloc::kCmdbufOffset);
    reloc.shift = uapi_get32(e, submit_reloc::kShift);
    Handle* cmdbuf = find_handle(reloc.cmdbuf_handle);
    Handle* target = find_handle(uapi_get32(e, submit_reloc::kTargetHandle));
    if (!cmdbuf || !target) [[unlikely]] return E::kEnoent;
    if ((reloc.cmdbuf_offset & 3) != 0 || reloc.cmdbuf_offset >= cmdbuf->buffer->size()) [[unlikely]] return E::kEinval;
    const NvTegraMapping mapping{target->buffer->device_address(client->client.shared_domain), target->buffer->size()};
    if (!relocation_target(mapping, uapi_get32(e, submit_reloc::kTargetOffset), &reloc.address)) [[unlikely]] return E::kEinval;
    if (!relocs.push_back(reloc) || !targets.push_back(target->buffer)) [[unlikely]] return E::kEnomem;
  }

  uint8_t syncpt_bytes[submit_syncpt::kSize] = {};
  if (!user_.read(uapi_get64(a, submit::kSyncpts), ByteView(syncpt_bytes, sizeof syncpt_bytes))) [[unlikely]] return E::kEfault;
  const uint32_t syncpoint = uapi_get32(ConstByteView(syncpt_bytes, sizeof syncpt_bytes), submit_syncpt::kId);
  const uint32_t increments = uapi_get32(ConstByteView(syncpt_bytes, sizeof syncpt_bytes), submit_syncpt::kIncrs);
  if (!device_.host1x().syncpoints().allocated(syncpoint)) [[unlikely]] return E::kEnoent;
  if (!client->has_syncpoint || syncpoint != client->syncpoint) [[unlikely]] return E::kEinval;   // only the context's own (status file)
  const uint32_t timeout_ms = uapi_get32(a, submit::kTimeout);
  const uint64_t timeout_us = timeout_ms != 0 && timeout_ms < 10'000 ? uint64_t{timeout_ms} * 1000 : kDefaultJobTimeoutUs;

  // The host1x firewall (10.7): every gather copied into one block the engine fetches, checked with the relocations that patch it (in order), then
  // patched there. The user's buffers are not changed.
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator, allocator);
  if (!job) [[unlikely]] return E::kEnomem;
  if (!job->gathers.allocate(allocator, total_words * 4, 64, gather_zone(device_.soc()))) [[unlikely]] return E::kEnomem;
  ArrayView<uint32_t> copy;
  if (!job->gathers.view().try_cast<uint32_t>(&copy)) [[unlikely]] return E::kEnomem;
  List<NvTegraCommand> commands(allocator);
  List<NvTegraRelocationSite> sites(allocator);
  List<NvTegraRelocation> patches(allocator);
  const NvTegraClient firewall = client->firewall();
  uint64_t next_reloc = 0, word = 0;
  for (const Cmdbuf& cmdbuf : cmdbufs) {
    ArrayView<uint32_t> gather = copy.subview(word, cmdbuf.words);
    ConstByteView source = cmdbuf.buffer->view().subview(cmdbuf.offset, uint64_t{cmdbuf.words} * 4);
    ByteReader reader(source);
    for (uint32_t& w : gather) w = reader.le32();
    sites.clear();
    patches.clear();
    while (next_reloc < relocs.count()) {
      const Reloc& reloc = relocs[next_reloc];
      if (reloc.cmdbuf_handle != cmdbuf.handle || reloc.cmdbuf_offset < cmdbuf.offset ||
          reloc.cmdbuf_offset - cmdbuf.offset >= uint64_t{cmdbuf.words} * 4) {
        break;
      }
      const uint32_t index = (reloc.cmdbuf_offset - cmdbuf.offset) / 4;
      if (!sites.push_back(NvTegraRelocationSite{index, reloc.shift}) ||
          !patches.push_back(NvTegraRelocation{index, reloc.shift, reloc.address, false})) [[unlikely]] {
        return E::kEnomem;
      }
      ++next_reloc;
    }
    if (!host1x_firewall(ArrayView<const uint32_t>(gather.data(), gather.size()), firewall, sites.view()).ok()) [[unlikely]] return E::kEinval;
    if (!apply_relocations(gather, patches.view()).ok()) [[unlikely]] return E::kEinval;
    NvTegraCommand command;
    command.kind = NvTegraCommandKind::Gather;
    command.words = cmdbuf.words;
    command.address = job->gathers.bus() + word * 4;
    if (!commands.push_back(command)) [[unlikely]] return E::kEnomem;
    word += cmdbuf.words;
  }
  if (next_reloc != relocs.count()) [[unlikely]] return E::kEinval;   // a relocation that patches no gather of the job
  for (const SharedPointer<NvTegraBuffer>& target : targets) {
    if (!job->buffers.push_back(target)) [[unlikely]] return E::kEnomem;
  }

  error = engine_get(client);
  if (error != 0) [[unlikely]] return error;
  job->client = client;
  job->powered = true;
  job->channel = client->channel;
  NvTegraJob description;
  description.engine_class = client->client.host1x_class;
  description.syncpoint = syncpoint;
  description.increments = increments;
  description.commands = commands.view();
  description.serialize = true;
  description.syncpoint_recovery = true;
  description.syncpoint_base = client->has_base && syncpoint == client->syncpoint ? static_cast<int32_t>(client->base) : -1;
  description.stream_id = client->client.fallback_stream_id;
  description.engine_stream_id_offset = client->client.stream_id_offset;
  description.timeout_us = timeout_us;
  error = push(job, description);
  if (error != 0) [[unlikely]] {
    if (job) finish(*job);
    return error;
  }
  uapi_put32(a, submit::kFence, jobs_[jobs_.count() - 1]->handle.end);
  return 0;
}

int NvTegraDrmFile::channel_submit(ByteView a) {
  Context* context = find_context(contexts_, uapi_get32(a, channel_submit::kContext));
  if (!context) [[unlikely]] return E::kEinval;
  allocators::IAllocator& allocator = device_.allocator();
  NvTegraHost1x& host1x = device_.host1x();
  // The in-fence: host1x fences become the job's leading waits (the pre-fences of 10.6); other fences were waited for by the syncobjs.
  NvTegraFence fences[kMaxInFences];
  uint32_t fence_count = 0;
  const uint32_t syncobj_in = uapi_get32(a, channel_submit::kSyncobjIn), syncobj_out = uapi_get32(a, channel_submit::kSyncobjOut);
  if (syncobj_in != 0) {
    if (!syncobjs_) [[unlikely]] return E::kEnoent;
    const int error = syncobjs_->in_fences(syncobj_in, ArrayView<NvTegraFence>(fences, kMaxInFences), &fence_count);
    if (error != 0) [[unlikely]] return error;
    if (fence_count > kMaxInFences) [[unlikely]] return E::kEinval;
  }
  if (syncobj_out != 0 && (!syncobjs_ || !syncobjs_->exists(syncobj_out))) [[unlikely]] return E::kEnoent;

  // The gather data, copied.
  const uint32_t data_words = uapi_get32(a, channel_submit::kGatherDataWords);
  if (data_words == 0) [[unlikely]] return E::kEinval;
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator, allocator);
  if (!job) [[unlikely]] return E::kEnomem;
  if (!job->gathers.allocate(allocator, uint64_t{data_words} * 4, 64, gather_zone(device_.soc()))) [[unlikely]] return E::kEnomem;
  ByteView gather_bytes = job->gathers.view().first(uint64_t{data_words} * 4);
  if (!user_.read(uapi_get64(a, channel_submit::kGatherDataPtr), gather_bytes)) [[unlikely]] return E::kEfault;
  // (the words are little-endian in user memory, as on every target this unit builds for, so the bytes are the words)
  static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);
  ArrayView<uint32_t> data;
  if (!gather_bytes.try_cast<uint32_t>(&data)) [[unlikely]] return E::kEnomem;

  // The buffers: each names a mapping and patches one word of the gather data with its address (10.8).
  ByteBuffer bytes(allocator);
  int error = copy_array(uapi_get64(a, channel_submit::kBufsPtr), uapi_get32(a, channel_submit::kNumBufs), submit_buf::kSize, kMaxSubmitArrayBytes, bytes);
  if (error != 0) [[unlikely]] return error;
  const uint32_t num_bufs = uapi_get32(a, channel_submit::kNumBufs);
  List<NvTegraRelocation> relocations(allocator);
  List<NvTegraMapping> mappings(allocator);
  for (uint32_t i = 0; i < num_bufs; ++i) {
    const ConstByteView e = bytes.view().subview(uint64_t{i} * submit_buf::kSize, submit_buf::kSize);
    const uint32_t flags = uapi_get32(e, submit_buf::kFlags);
    if (flags & ~kSubmitRelocSectorLayout) [[unlikely]] return E::kEinval;
    const uint32_t id = uapi_get32(e, submit_buf::kMapping);
    const Mapping* mapping = nullptr;
    for (const Mapping& m : context->mappings) {
      if (m.id == id) mapping = &m;
    }
    if (!mapping) [[unlikely]] return E::kEinval;
    NvTegraRelocation relocation;
    relocation.word = uapi_get32(e, submit_buf::kGatherOffsetWords);
    relocation.shift = uapi_get32(e, submit_buf::kShift);
    relocation.sector_layout = (flags & kSubmitRelocSectorLayout) != 0;
    if (relocation.word >= data_words || relocation.shift >= 64) [[unlikely]] return E::kEinval;
    const NvTegraMapping range{mapping->iova, mapping->bytes};
    if (!relocation_target(range, uapi_get64(e, submit_buf::kTargetOffset), &relocation.address)) [[unlikely]] return E::kEinval;
    if (!relocations.push_back(relocation) || !mappings.push_back(range) || !job->buffers.push_back(mapping->buffer)) [[unlikely]] return E::kEnomem;
    if (mapping->context_mapping && !job->context_mappings.push_back(mapping->context_mapping)) [[unlikely]] return E::kEnomem;
  }
  if (!apply_relocations(data, relocations.view()).ok()) [[unlikely]] return E::kEinval;

  // The job's syncpoint.
  if (uapi_get32(a, channel_submit::kSyncptFlags) != 0) [[unlikely]] return E::kEinval;
  const uint32_t syncpoint = uapi_get32(a, channel_submit::kSyncptId);
  bool allocated_here = false;
  for (const uint32_t own : syncpoints_) allocated_here |= own == syncpoint;
  if (!allocated_here) [[unlikely]] return E::kEinval;

  // The commands.
  error = copy_array(uapi_get64(a, channel_submit::kCmdsPtr), uapi_get32(a, channel_submit::kNumCmds), submit_cmd::kSize, kMaxSubmitArrayBytes, bytes);
  if (error != 0) [[unlikely]] return error;
  const uint32_t num_cmds = uapi_get32(a, channel_submit::kNumCmds);
  NvTegraDrmDevice::ClientState* client = context->client;
  List<NvTegraCommand> commands(allocator);
  for (uint32_t i = 0; i < fence_count; ++i) {
    if (fences[i].syncpoint >= device_.soc().syncpoints) [[unlikely]] return E::kEinval;
    if (host1x.syncpoints().owns(fences[i].syncpoint) && host1x.syncpoints().reached(fences[i].syncpoint, fences[i].threshold)) continue;   // signalled
    NvTegraCommand wait;
    wait.kind = NvTegraCommandKind::Wait;
    wait.syncpoint = fences[i].syncpoint;
    wait.value = fences[i].threshold;
    if (!commands.push_back(wait)) [[unlikely]] return E::kEnomem;
  }
  const NvTegraClient firewall = client->firewall();
  uint32_t class_state = client->client.host1x_class;
  uint32_t offset = 0;
  for (uint32_t i = 0; i < num_cmds; ++i) {
    const ConstByteView e = bytes.view().subview(uint64_t{i} * submit_cmd::kSize, submit_cmd::kSize);
    if (uapi_get32(e, submit_cmd::kFlags) != 0) [[unlikely]] return E::kEinval;
    const uint32_t type = uapi_get32(e, submit_cmd::kType);
    NvTegraCommand command;
    if (type == kSubmitCmdGatherUptr) {
      if (uapi_get32(e, 12) != 0 || uapi_get32(e, 16) != 0 || uapi_get32(e, 20) != 0) [[unlikely]] return E::kEinval;
      const uint32_t words = uapi_get32(e, submit_cmd::kWords);
      if (words > kMaxGatherWords) [[unlikely]] return E::kEinval;
      uint32_t next = 0;
      if (__builtin_add_overflow(offset, words, &next) || next > data_words) [[unlikely]] return E::kEinval;
      const ArrayView<const uint32_t> gather(data.data() + offset, words);
      if (!drm_firewall(gather, firewall, mappings.view(), &class_state).ok()) [[unlikely]] return E::kEinval;
      if (words == 0) continue;   // (nothing to fetch)
      command.kind = NvTegraCommandKind::Gather;
      command.words = words;
      command.address = job->gathers.bus() + uint64_t{offset} * 4;
      offset = next;
    } else if (type == kSubmitCmdWaitSyncpt || type == kSubmitCmdWaitSyncptRelative) {
      if (uapi_get32(e, 16) != 0 || uapi_get32(e, 20) != 0) [[unlikely]] return E::kEinval;
      command.syncpoint = uapi_get32(e, submit_cmd::kId);
      command.value = uapi_get32(e, submit_cmd::kValue);
      if (type == kSubmitCmdWaitSyncptRelative) {
        if (command.syncpoint != syncpoint) [[unlikely]] return E::kEinval;   // only the job's own syncpoint
        command.kind = NvTegraCommandKind::WaitRelative;
      } else {
        if (command.syncpoint >= device_.soc().syncpoints) [[unlikely]] return E::kEinval;
        command.kind = NvTegraCommandKind::Wait;
      }
    } else {
      return E::kEinval;
    }
    if (!commands.push_back(command)) [[unlikely]] return E::kEnomem;
  }
  if (offset == 0) [[unlikely]] return E::kEinval;   // at least one gather
  if (commands.count() > kMaxJobCommands) [[unlikely]] return E::kEinval;

  error = engine_get(client);
  if (error != 0) [[unlikely]] return error;
  job->client = client;
  job->powered = true;
  job->channel = client->channel;
  NvTegraJob description;
  description.engine_class = client->client.host1x_class;
  description.syncpoint = syncpoint;
  description.increments = uapi_get32(a, channel_submit::kSyncptIncrements);
  description.commands = commands.view();
  description.serialize = true;
  // 10.6 step 4: the job's memory context, or the engine's own stream ID.
  job->memory = context->memory;
  description.stream_id = context->memory ? context->memory->stream_id() : client->client.fallback_stream_id;
  description.engine_stream_id_offset = client->client.stream_id_offset;
  description.timeout_us = kDefaultJobTimeoutUs;
  error = push(job, description);
  if (error != 0) [[unlikely]] {
    if (job) finish(*job);
    return error;
  }
  const uint32_t end = jobs_[jobs_.count() - 1]->handle.end;
  uapi_put32(a, channel_submit::kSyncptValue, end);
  if (syncobj_out != 0) syncobjs_->set_fence(syncobj_out, NvTegraFence{syncpoint, end});
  return 0;
}

// --- jobs and closing

void NvTegraDrmFile::finish(Job& job) {
  job.context_mappings.clear();   // (unmapped from the context before the buffers can go)
  job.memory = SharedPointer<NvTegraMemoryContextLease>();
  job.buffers.clear();
  job.gathers.release();
  if (job.powered) engine_put(job.client);
  job.powered = false;
}

void NvTegraDrmFile::reap(bool wait) {
  const bool pump = device_.host1x().needs_pump();
  for (uint64_t i = 0; i < jobs_.count();) {
    Job& job = *jobs_[i];
    // Waiting: up to the job's timeout and a second for the recovery, after which the fence is failed either way.
    const uint64_t timeout = wait ? job.timeout_us + 1'000'000 : 0;
    if (job.channel->wait(job.handle, timeout, pump) == driver::FenceStatus::TimedOut && !wait) {
      ++i;
      continue;
    }
    finish(job);
    (void)jobs_.remove_at(i);
  }
}

uint32_t NvTegraDrmFile::jobs_in_flight() {
  kernel::ScopedMutex guard(mutex_);
  reap(false);
  return static_cast<uint32_t>(jobs_.count());
}

void NvTegraDrmFile::close() {
  kernel::ScopedMutex guard(mutex_);
  if (closed_) return;
  closed_ = true;
  reap(true);
  for (UniquePointer<Job>& job : jobs_) finish(*job);   // (a job whose wait still timed out: its fence is failed by now or by the channel's stop)
  jobs_.clear();
  for (UniquePointer<Context>& context : legacy_contexts_) close_context(*context);
  legacy_contexts_.clear();
  for (UniquePointer<Context>& context : contexts_) close_context(*context);
  contexts_.clear();
  for (const uint32_t id : syncpoints_) device_.host1x().free_syncpoint(id);
  syncpoints_.clear();
  handles_.clear();
}

}  // namespace hardware::nv_tegra
