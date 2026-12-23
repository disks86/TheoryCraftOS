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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspEngineTypes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"

namespace hardware::nv_gsp {

namespace {

using S = NvGspRpcStatus;

// 17.1 host classes, 13 engine classes, 12.1 display classes, one row per family of NvGspFamily (in its order).
constexpr NvGspClasses kClasses[] = {
    // Tu10x
    {0xc461, 0xc46f, 0x902d, 0xa140, 0xc5b5, 0xc4b0, 0xc4b7, 0, 0, 0xc597, 0xc5c0, 0xc570, 0xc373, 0xc57d, 0xc57e, 0xc57b, 0xc57a},
    // Tu11x
    {0xc461, 0xc46f, 0x902d, 0xa140, 0xc5b5, 0xc4b0, 0xc4b7, 0, 0, 0xc597, 0xc5c0, 0xc570, 0xc373, 0xc57d, 0xc57e, 0xc57b, 0xc57a},
    // Ga100 (no NVENC, no display)
    {0xc561, 0xc56f, 0x902d, 0xa140, 0xc6b5, 0xc6b0, 0, 0, 0, 0xc697, 0xc6c0, 0, 0, 0, 0, 0, 0},
    // Ga10x
    {0xc561, 0xc56f, 0x902d, 0xa140, 0xc7b5, 0xc7b0, 0xc7b7, 0, 0xc7fa, 0xc797, 0xc7c0, 0xc670, 0xc373, 0xc67d, 0xc67e, 0xc67b, 0xc67a},
    // Ad10x
    {0xc561, 0xc56f, 0x902d, 0xa140, 0xc7b5, 0xc9b0, 0xc9b7, 0, 0xc9fa, 0xc997, 0xc9c0, 0xc770, 0xc373, 0xc77d, 0xc67e, 0xc67b, 0xc67a},
    // Gh100 (no NVENC, no display)
    {0xc661, 0xc86f, 0x902d, 0xa140, 0xc8b5, 0xb8b0, 0, 0xb8d1, 0xb8fa, 0xcb97, 0xcbc0, 0, 0, 0, 0, 0, 0},
    // Gb10x (no NVENC, no display)
    {0xc661, 0xc96f, 0x902d, 0xcd40, 0xc9b5, 0xcdb0, 0, 0xcdd1, 0xcdfa, 0xcd97, 0xcdc0, 0, 0, 0, 0, 0, 0},
    // Gb20x
    {0xc761, 0xca6f, 0x902d, 0xcd40, 0xcab5, 0xcfb0, 0xcfb7, 0xcfd1, 0xcffa, 0xce97, 0xcec0, 0xca70, 0xca73, 0xca7d, 0xca7e, 0xca7b, 0xca7a},
};
static_assert(sizeof(kClasses) / sizeof(kClasses[0]) == static_cast<uint32_t>(NvGspFamily::Gb20x) + 1);

ArrayView<const uint32_t> engine_table(NvGspVersion version) {
  if (version == NvGspVersion::R535) return ArrayView<const uint32_t>(k535RmToNv2080EngineType, sizeof(k535RmToNv2080EngineType) / sizeof(uint32_t));
  return ArrayView<const uint32_t>(k570RmToNv2080EngineType, sizeof(k570RmToNv2080EngineType) / sizeof(uint32_t));
}

NvGspRmResult engine_fail(S status) {
  NvGspRmResult result;
  result.status = status;
  return result;
}

}  // namespace

const NvGspClasses& nv_gsp_classes(NvGspFamily family) { return kClasses[static_cast<uint32_t>(family)]; }

uint32_t nv_gsp_engine_class(NvGspFamily family, NvGspEngineKind kind) {
  const NvGspClasses& c = nv_gsp_classes(family);
  switch (kind) {
    case NvGspEngineKind::Graphics: return c.threed;
    case NvGspEngineKind::Copy: return c.copy;
    case NvGspEngineKind::Nvdec: return c.nvdec;
    case NvGspEngineKind::Nvenc: return c.nvenc;
    case NvGspEngineKind::Nvjpg: return c.nvjpg;
    case NvGspEngineKind::Ofa: return c.ofa;
    case NvGspEngineKind::Other: break;
  }
  return 0;
}

Optional<uint32_t> nv_gsp_nv2080_engine_type(NvGspVersion version, uint32_t rm_engine_type) {
  const ArrayView<const uint32_t> table = engine_table(version);
  if (rm_engine_type >= table.size()) return {};
  const uint32_t type = table[rm_engine_type];
  if (type == kNoEngineType) return {};
  return type;
}

uint32_t nv_gsp_rm_engine_type_sw(NvGspVersion version) {
  return static_cast<uint32_t>(version == NvGspVersion::R535 ? r535::RM_ENGINE_TYPE_SW : r570::RM_ENGINE_TYPE_SW);
}

NvGspEngineId nv_gsp_engine_id(NvGspVersion version, uint32_t t) {
  NvGspEngineId id;
  if (t - kNv2080Gr0 < 8) return {NvGspEngineKind::Graphics, t - kNv2080Gr0};
  if (t - kNv2080Copy0 < 10) return {NvGspEngineKind::Copy, t - kNv2080Copy0};
  if (t - kNv2080Nvdec0 < 8) return {NvGspEngineKind::Nvdec, t - kNv2080Nvdec0};
  if (t - kNv2080Nvenc0 < 3) return {NvGspEngineKind::Nvenc, t - kNv2080Nvenc0};
  if (t - kNv2080Nvjpeg0 < 8) return {NvGspEngineKind::Nvjpg, t - kNv2080Nvjpeg0};
  if (t == kNv2080Ofa0) return {NvGspEngineKind::Ofa, 0};
  if (version == NvGspVersion::R570) {
    if (t - r570::NV2080_ENGINE_TYPE_COPY10 < 10) return {NvGspEngineKind::Copy, static_cast<uint32_t>(10 + t - r570::NV2080_ENGINE_TYPE_COPY10)};
    if (t == r570::NV2080_ENGINE_TYPE_OFA1) return {NvGspEngineKind::Ofa, 1};
    if (t == r570::NV2080_ENGINE_TYPE_NVENC3) return {NvGspEngineKind::Nvenc, 3};
  }
  return id;
}

// --- K1

const NvGspControlCallEntry* nv_gsp_find_control(uint32_t number) {
  uint32_t low = 0, high = kControlCallCount;
  while (low < high) {
    const uint32_t mid = low + (high - low) / 2;
    if (kControlCalls[mid].number < number) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  if (low < kControlCallCount && kControlCalls[low].number == number) return &kControlCalls[low];
  return nullptr;
}

Optional<uint32_t> nv_gsp_control_number(NvGspVersion version, uint32_t number_570) {
  if (version == NvGspVersion::R570) return number_570;
  const NvGspControlCallEntry* entry = nv_gsp_find_control(number_570);
  if (entry == nullptr || entry->number_535 == kCtrlNo535Number) return {};
  return entry->number_535;
}

// --- 13

bool nv_gsp_engine_object_params(NvGspVersion version, uint32_t nv2080_type, ByteBuffer* out) {
  out->clear();
  const NvGspEngineId id = nv_gsp_engine_id(version, nv2080_type);
  switch (id.kind) {
    case NvGspEngineKind::Graphics:
      return true;
    case NvGspEngineKind::Copy: {
      namespace C = r535::NVC0B5_ALLOCATION_PARAMETERS;
      if (!out->put_zeros(C::kBytes)) [[unlikely]] return false;
      put32(out->writable_view(), C::kVersion, 1);
      put32(out->writable_view(), C::kEngineType, nv2080_type);
      return true;
    }
    case NvGspEngineKind::Nvdec:
    case NvGspEngineKind::Nvenc:
    case NvGspEngineKind::Nvjpg: {
      // NV_BSP_, NV_MSENC_ and NV_NVJPG_ALLOCATION_PARAMETERS share one layout.
      namespace B = r535::NV_BSP_ALLOCATION_PARAMETERS;
      static_assert(B::kBytes == r535::NV_MSENC_ALLOCATION_PARAMETERS::kBytes && B::kBytes == r535::NV_NVJPG_ALLOCATION_PARAMETERS::kBytes);
      static_assert(B::kEngineInstance == r535::NV_MSENC_ALLOCATION_PARAMETERS::kEngineInstance &&
                    B::kEngineInstance == r535::NV_NVJPG_ALLOCATION_PARAMETERS::kEngineInstance);
      if (!out->put_zeros(B::kBytes)) [[unlikely]] return false;
      put32(out->writable_view(), B::kSize, B::kBytes);
      put32(out->writable_view(), B::kEngineInstance, id.instance);
      return true;
    }
    case NvGspEngineKind::Ofa: {
      if (version == NvGspVersion::R535) {
        namespace O = r535::NV_OFA_ALLOCATION_PARAMETERS;
        if (id.instance != 0) [[unlikely]] return false;   // 535.113.01 has one OFA and no engineInstance
        if (!out->put_zeros(O::kBytes)) [[unlikely]] return false;
        put32(out->writable_view(), O::kSize, O::kBytes);
        return true;
      }
      namespace O = r570::NV_OFA_ALLOCATION_PARAMETERS;
      if (!out->put_zeros(O::kBytes)) [[unlikely]] return false;
      put32(out->writable_view(), O::kSize, O::kBytes);
      put32(out->writable_view(), O::kEngineInstance, id.instance);
      return true;
    }
    case NvGspEngineKind::Other:
      break;
  }
  return false;
}

// --- 14.3

bool nv_gsp_parse_hotplug(ConstByteView data, NvGspHotplug* out) {
  namespace H = r535::Nv2080HotplugNotification;
  if (data.size() < H::kBytes) [[unlikely]] return false;
  out->plugged = get32(data, H::kPlugDisplayMask);
  out->unplugged = get32(data, H::kUnplugDisplayMask);
  return true;
}

bool nv_gsp_parse_dp_irq(ConstByteView data, uint32_t* display_id) {
  namespace D = r535::Nv2080DpIrqNotification;
  if (data.size() < D::kBytes) [[unlikely]] return false;
  *display_id = get32(data, D::kDisplayId);
  return true;
}

// --- 17.2

bool nv_gsp_client_params(NvGspVersion version, uint32_t client, StringView name, ByteBuffer* out) {
  out->clear();
  const uint32_t bytes = version == NvGspVersion::R535 ? r535::NV0000_ALLOC_PARAMETERS::kBytes : r570::NV0000_ALLOC_PARAMETERS::kBytes;
  namespace P = r535::NV0000_ALLOC_PARAMETERS;   // the 570.144 layout adds pOsPidInfo at the end (left 0)
  static_assert(P::kProcessName == r570::NV0000_ALLOC_PARAMETERS::kProcessName && P::kHClient == r570::NV0000_ALLOC_PARAMETERS::kHClient);
  if (!out->put_zeros(bytes)) [[unlikely]] return false;
  const ByteView p = out->writable_view();
  put32(p, P::kHClient, client);
  put32(p, P::kProcessID, 0xffffffffu);
  // processName[100]: the name, truncated so that the terminator always fits.
  const uint64_t length = name.size() < r535::NV_PROC_NAME_MAX_LENGTH - 1 ? name.size() : r535::NV_PROC_NAME_MAX_LENGTH - 1;
  (void)p.subview(P::kProcessName, length).copy_from(ConstByteView(reinterpret_cast<const uint8_t*>(name.data()), length));
  return true;
}

NvGspRmResult NvGspRmClient::create(uint32_t index, StringView name, bool with_subdevice) {
  if (client_ != 0 || index > kMaxClientIndex) [[unlikely]] return engine_fail(S::InvalidArgument);
  const NvGspVersion version = rpc_.version();
  const uint32_t client = kClientHandleBase | index;
  ByteBuffer params(rpc_.allocator());
  if (!nv_gsp_client_params(version, client, name, &params)) [[unlikely]] return engine_fail(S::OutOfMemory);
  // The client: hParent = hObject = the client handle (17.2).
  NvGspRmResult result = nv_gsp_rm_alloc(rpc_, client, client, client, static_cast<uint32_t>(r535::NV01_ROOT), params.view(), nullptr);
  if (!result.ok()) [[unlikely]] return result;
  client_ = client;

  params.clear();
  namespace D = r535::NV0080_ALLOC_PARAMETERS;
  if (!params.put_zeros(D::kBytes)) [[unlikely]] {
    (void)destroy();
    return engine_fail(S::OutOfMemory);
  }
  put32(params.writable_view(), D::kHClientShare, client);
  result = alloc(client, kDeviceHandle, static_cast<uint32_t>(r535::NV01_DEVICE_0), params.view());
  if (!result.ok()) [[unlikely]] {
    (void)destroy();
    return result;
  }
  if (!with_subdevice) return result;
  params.clear();
  namespace B = r535::NV2080_ALLOC_PARAMETERS;
  if (!params.put_zeros(B::kBytes)) [[unlikely]] {
    (void)destroy();
    return engine_fail(S::OutOfMemory);
  }
  result = alloc(kDeviceHandle, kSubdeviceHandle, static_cast<uint32_t>(r535::NV20_SUBDEVICE_0), params.view());   // subDeviceId 0
  if (!result.ok()) [[unlikely]] {
    (void)destroy();
    return result;
  }
  return result;
}

NvGspRmResult NvGspRmClient::alloc(uint32_t parent, uint32_t handle, uint32_t class_id, ConstByteView params, ByteBuffer* params_out) {
  if (client_ == 0 || handle == 0) [[unlikely]] return engine_fail(S::InvalidArgument);
  {
    kernel::ScopedMutex guard(mutex_);
    // Reserve the slot first, so that an object RM created is never lost for want of host memory.
    if (!objects_.reserve(objects_.count() + 1)) [[unlikely]] return engine_fail(S::OutOfMemory);
  }
  const NvGspRmResult result = nv_gsp_rm_alloc(rpc_, client_, parent, handle, class_id, params, params_out);
  if (!result.ok()) return result;
  kernel::ScopedMutex guard(mutex_);
  if (!objects_.push_back(Object{handle, parent, class_id})) [[unlikely]] {
    // Another thread used the reserved slot meanwhile and growing failed: RM has the object, so free it again rather than lose track.
    (void)nv_gsp_rm_free(rpc_, client_, handle);
    return engine_fail(S::OutOfMemory);
  }
  return result;
}

void NvGspRmClient::forget_locked(uint32_t handle) {
  // The object and, transitively, every tracked object under it (RM frees descendants with their parent). Children are found again after
  // each removal, so the indices never go stale.
  for (;;) {
    uint32_t child = 0;
    for (const Object& object : objects_) {
      if (object.parent == handle && object.handle != handle) {
        child = object.handle;
        break;
      }
    }
    if (child == 0) break;
    forget_locked(child);
  }
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    if (objects_[i].handle == handle) {
      (void)objects_.remove_at(i);
      break;
    }
  }
  for (uint64_t i = 0; i < events_.count(); ++i) {
    if (events_[i].handle == handle) {
      (void)events_.remove_at(i);
      break;
    }
  }
}

NvGspRmResult NvGspRmClient::free(uint32_t handle) {
  if (client_ == 0) [[unlikely]] return engine_fail(S::InvalidArgument);
  const NvGspRmResult result = nv_gsp_rm_free(rpc_, client_, handle);
  if (!result.ok()) return result;
  kernel::ScopedMutex guard(mutex_);
  forget_locked(handle);
  return result;
}

NvGspRmResult NvGspRmClient::free_tree(uint32_t handle) {
  if (client_ == 0 || handle == 0) [[unlikely]] return engine_fail(S::InvalidArgument);
  for (;;) {
    uint32_t newest = 0;
    {
      kernel::ScopedMutex guard(mutex_);
      const uint64_t count = objects_.count();
      // The newest tracked object whose chain of parents reaches `handle` (the walk is bounded by the count, so a malformed chain ends).
      for (uint64_t i = count; i > 0 && newest == 0; --i) {
        const Object& candidate = objects_[i - 1];
        if (candidate.handle == handle) continue;
        uint32_t parent = candidate.parent;
        for (uint64_t depth = 0; depth < count && parent != 0; ++depth) {
          if (parent == handle) {
            newest = candidate.handle;
            break;
          }
          uint32_t next = 0;
          for (const Object& object : objects_) {
            if (object.handle == parent) {
              next = object.parent;
              break;
            }
          }
          if (next == parent) break;
          parent = next;
        }
      }
    }
    if (newest == 0) break;
    const NvGspRmResult result = free(newest);
    if (!result.ok()) [[unlikely]] return result;
  }
  return free(handle);
}

NvGspRmResult NvGspRmClient::destroy() {
  NvGspRmResult first;
  if (client_ == 0) return first;
  for (;;) {
    uint32_t handle = 0;
    {
      kernel::ScopedMutex guard(mutex_);
      if (objects_.count() == 0) break;
      handle = objects_[objects_.count() - 1].handle;
      (void)objects_.remove_at(objects_.count() - 1);
    }
    const NvGspRmResult result = nv_gsp_rm_free(rpc_, client_, handle);
    if (!result.ok() && first.ok()) first = result;
  }
  const NvGspRmResult result = nv_gsp_rm_free(rpc_, client_, client_);
  if (!result.ok() && first.ok()) first = result;
  kernel::ScopedMutex guard(mutex_);
  events_.clear();
  client_ = 0;
  return first;
}

uint64_t NvGspRmClient::tracked_objects() const {
  kernel::ScopedMutex guard(mutex_);
  return objects_.count();
}

bool NvGspRmClient::tracks(uint32_t handle) const {
  kernel::ScopedMutex guard(mutex_);
  for (const Object& object : objects_) {
    if (object.handle == handle) return true;
  }
  return false;
}

NvGspRmResult NvGspRmClient::alloc_event(uint32_t notifier, uint64_t cookie, uint32_t* handle) {
  *handle = 0;
  if (client_ == 0) [[unlikely]] return engine_fail(S::InvalidArgument);
  uint32_t n = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    if (events_.count() >= kMaxEvents || next_event_ > 0xffff) [[unlikely]] return engine_fail(S::NoSlot);
    if (!events_.reserve(events_.count() + 1)) [[unlikely]] return engine_fail(S::OutOfMemory);
    n = next_event_++;
  }
  const uint32_t object = kEventHandleBase + n;
  // 14.3 step 1: NV0005_ALLOC_PARAMETERS.
  namespace E = r535::NV0005_ALLOC_PARAMETERS;
  uint8_t bytes[E::kBytes] = {};
  const ByteView p(bytes, sizeof(bytes));
  put32(p, E::kHParentClient, client_);
  put32(p, E::kHSrcResource, 0);
  put32(p, E::kHClass, static_cast<uint32_t>(r535::NV01_EVENT_KERNEL_CALLBACK_EX));
  put32(p, E::kNotifyIndex, kNotifyIndexWithData | notifier);
  put64(p, E::kData, cookie);
  NvGspRmResult result = alloc(kSubdeviceHandle, object, static_cast<uint32_t>(r535::NV01_EVENT_KERNEL_CALLBACK_EX), ConstByteView(bytes, sizeof(bytes)));
  if (!result.ok()) [[unlikely]] return result;
  // 14.3 step 2: enable it, repeating.
  namespace N = r535::NV2080_CTRL_EVENT_SET_NOTIFICATION_PARAMS;
  uint8_t notify[N::kBytes] = {};
  put32(ByteView(notify, sizeof(notify)), N::kEvent, notifier);
  put32(ByteView(notify, sizeof(notify)), N::kAction, kEventActionRepeat);
  result = control(kSubdeviceHandle, static_cast<uint32_t>(r535::NV2080_CTRL_CMD_EVENT_SET_NOTIFICATION), ByteView(notify, sizeof(notify)));
  if (!result.ok()) [[unlikely]] {
    if (!free(object).ok()) [[unlikely]] {
      // RM still holds the object: keep it registered and name it, so the caller can retry with free_event().
      kernel::ScopedMutex guard(mutex_);
      if (events_.push_back(EventObject{object, notifier, cookie})) *handle = object;
    }
    return result;
  }
  bool stored = false;
  {
    kernel::ScopedMutex guard(mutex_);
    stored = events_.push_back(EventObject{object, notifier, cookie});   // (reserved above; only a racing registration can fail here)
  }
  if (!stored) [[unlikely]] {
    (void)free(object);   // (cannot be registered for a retry: there was no room)
    return engine_fail(S::OutOfMemory);
  }
  *handle = object;
  return result;
}

NvGspRmResult NvGspRmClient::free_event(uint32_t handle) {
  {
    kernel::ScopedMutex guard(mutex_);
    bool known = false;
    for (const EventObject& event : events_) known |= event.handle == handle;
    if (!known) [[unlikely]] return engine_fail(S::InvalidArgument);
  }
  return free(handle);
}

bool NvGspRmClient::route_event(const NvGspPostEvent& event, NvGspRoutedEvent* out) const {
  kernel::ScopedMutex guard(mutex_);
  if (client_ == 0 || (event.client & kMaxClientIndex) != index()) return false;
  for (const EventObject& object : events_) {
    if (object.handle == event.event) {
      out->handle = object.handle;
      out->notifier = object.notifier;
      out->cookie = object.cookie;
      out->data = event.event_data;
      return true;
    }
  }
  return false;
}

}  // namespace hardware::nv_gsp
