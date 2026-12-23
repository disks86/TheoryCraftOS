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

// The host's RM objects (docs/Hardware/Nvidia/GspRm.md sections 13, 14.3, 17.1, 17.2):
//
//   - the handles NVIDIA's and nouveau's drivers use (17.2) and the per-chip classes: host classes (17.1), engine classes (13) and display
//     classes (12.1);
//   - NvGspRmClient: one RM client with its device and subdevice (both NV0000_ALLOC_PARAMETERS layouts), every object allocated through it
//     tracked so that teardown frees them in reverse order (15.1 step 1), and its event objects (14.3: NV01_EVENT_KERNEL_CALLBACK_EX,
//     EVENT_SET_NOTIFICATION) with the routing of POST_EVENT to them and the hotplug and DP IRQ data decoded;
//   - the engine-object allocation parameters of 13;
//   - the RM_ENGINE_TYPE to NV2080_ENGINE_TYPE translation (10.6, generated in NvGspEngineTypes.hpp);
//   - the control-call table of GspRm.ControlCalls.md (generated in NvGspControlCalls.hpp) with lookups by number and the 535.113.01 number.
//
// Threads: NvGspRmClient may be used from several threads; its object and event lists are guarded by one mutex that is never held across an
// RPC. route_event() runs on the event-dispatching thread and takes the same mutex briefly.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspControlCalls.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspEvents.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_gsp {

// --- 17.2 handles

inline constexpr uint32_t kClientHandleBase = 0xc1d00000;   // | client index
inline constexpr uint32_t kDeviceHandle = 0xde1d0000;
inline constexpr uint32_t kSubdeviceHandle = 0x5d1d0000;
inline constexpr uint32_t kVaSpaceHandle = 0x90f10000;
inline constexpr uint32_t kChannelHandleBase = 0xf1f00000;  // | chid
inline constexpr uint32_t kGrObjectHandle = 0x97000000;
inline constexpr uint32_t kEventHandleBase = 0x007e0000;    // + n
inline constexpr uint32_t kDisplayCommonHandle = 0x00730000;
inline constexpr uint32_t kSuspendMemoryHandleBase = 0xcaf00003;
inline constexpr uint32_t kMaxClientIndex = 0xffff;          // POST_EVENT carries the index in hClient bits 15:0 (14.2)

// --- 17.1, 13, 12.1 classes per chip family

struct NvGspClasses {
  // Host classes (17.1).
  uint32_t usermode = 0, gpfifo = 0, twod = 0, inline_to_memory = 0;
  // Engine classes (13); 0 = the family has no such engine.
  uint32_t copy = 0, nvdec = 0, nvenc = 0, nvjpg = 0, ofa = 0, threed = 0, compute = 0;
  // Display classes (12.1); all 0 without a display engine.
  uint32_t disp_root = 0, disp_caps = 0, disp_core = 0, disp_window = 0, disp_window_immediate = 0, disp_cursor = 0;
};
[[nodiscard]] const NvGspClasses& nv_gsp_classes(NvGspFamily family);

// --- 10.6 engine types

// The NV2080_ENGINE_TYPE of a device-info RM_ENGINE_TYPE in a version; empty for a type with no NV2080 counterpart or out of range.
[[nodiscard]] Optional<uint32_t> nv_gsp_nv2080_engine_type(NvGspVersion version, uint32_t rm_engine_type);
// RM_ENGINE_TYPE_SW of a version (0x2c in 535.113.01, 0x2d in 570.144): skipped when building runlists.
[[nodiscard]] uint32_t nv_gsp_rm_engine_type_sw(NvGspVersion version);

// NV2080 engine-type ranges (10.6).
inline constexpr uint32_t kNv2080Gr0 = 0x01;
inline constexpr uint32_t kNv2080Copy0 = 0x09;
inline constexpr uint32_t kNv2080Nvdec0 = 0x13;
inline constexpr uint32_t kNv2080Nvenc0 = 0x1b;
inline constexpr uint32_t kNv2080Nvjpeg0 = 0x2b;
inline constexpr uint32_t kNv2080Ofa0 = 0x33;
enum class NvGspEngineKind : uint8_t { Other, Graphics, Copy, Nvdec, Nvenc, Nvjpg, Ofa };
struct NvGspEngineId {
  NvGspEngineKind kind = NvGspEngineKind::Other;
  uint32_t instance = 0;
};
// The kind and instance of an NV2080 engine type of a version (570.144 adds COPY10..19, NVENC3 and OFA1).
[[nodiscard]] NvGspEngineId nv_gsp_engine_id(NvGspVersion version, uint32_t nv2080_type);

// --- K1 the control-call table

[[nodiscard]] const NvGspControlCallEntry* nv_gsp_find_control(uint32_t number);
// The number to send for a 570.144 command in a version: the same, the 535.113.01 number, or empty when 535.113.01 has no such call.
[[nodiscard]] Optional<uint32_t> nv_gsp_control_number(NvGspVersion version, uint32_t number_570);

// --- 13 engine-object allocation parameters

// Writes into `out` the allocation parameters of an engine object on the engine of NV2080 type `nv2080_type`: CE takes {version 1,
// engineType}, NVDEC/NVENC/NVJPG {size, prohibitMultipleInstances 0, engineInstance}, OFA {size, prohibitMultipleInstances 0} plus
// engineInstance on 570.144; Graphics (3D, compute, 2D, inline-to-memory) takes none (`out` empty). False for any other engine (or OFA1
// on 535.113.01) and on an allocation failure.
[[nodiscard]] bool nv_gsp_engine_object_params(NvGspVersion version, uint32_t nv2080_type, ByteBuffer* out);
// The engine class of `kind` for the family (0 when the family has none).
[[nodiscard]] uint32_t nv_gsp_engine_class(NvGspFamily family, NvGspEngineKind kind);

// --- 14.3 notifications

inline constexpr uint32_t kNotifierHotplug = 1;   // NV2080_NOTIFIERS_HOTPLUG
inline constexpr uint32_t kNotifierDpIrq = 7;     // NV2080_NOTIFIERS_DP_IRQ
inline constexpr uint32_t kNotifyIndexWithData = 0x04000000;
inline constexpr uint32_t kEventActionRepeat = 2;

struct NvGspHotplug {
  uint32_t plugged = 0, unplugged = 0;   // display-ID masks
};
[[nodiscard]] bool nv_gsp_parse_hotplug(ConstByteView event_data, NvGspHotplug* out);
[[nodiscard]] bool nv_gsp_parse_dp_irq(ConstByteView event_data, uint32_t* display_id);

// A POST_EVENT matched to the event object it names.
struct NvGspRoutedEvent {
  uint32_t handle = 0;         // the event object
  uint32_t notifier = 0;       // the NV2080_NOTIFIERS_* index it was registered for
  uint64_t cookie = 0;         // the `data` given at registration
  ConstByteView data;          // the event data (a view into the POST_EVENT payload)
};

// --- 17.2 the client

class NvGspRmClient {
 public:
  static constexpr uint32_t kMaxEvents = 64;

  explicit NvGspRmClient(NvGspRpc& rpc) : rpc_(rpc), objects_(rpc.allocator()), events_(rpc.allocator()) {}
  NvGspRmClient(const NvGspRmClient&) = delete;
  NvGspRmClient& operator=(const NvGspRmClient&) = delete;

  // Allocates the client (handle kClientHandleBase | index, processID 0xffffffff, `process_name` truncated to 99 bytes), its device and,
  // unless `with_subdevice` is false (the temporary client of the 535.113.01 FBSR, 15.2), its subdevice. On a failure the objects already
  // created are freed again.
  [[nodiscard]] NvGspRmResult create(uint32_t index, StringView process_name, bool with_subdevice = true);
  bool created() const { return client_ != 0; }
  uint32_t client() const { return client_; }
  uint32_t index() const { return client_ & kMaxClientIndex; }
  uint32_t device() const { return kDeviceHandle; }
  uint32_t subdevice() const { return kSubdeviceHandle; }
  NvGspRpc& rpc() const { return rpc_; }

  // GSP_RM_ALLOC under `parent` in this client; the object is tracked when RM accepted it.
  [[nodiscard]] NvGspRmResult alloc(uint32_t parent, uint32_t handle, uint32_t class_id, ConstByteView params, ByteBuffer* params_out = nullptr);
  // FREE of a tracked (or untracked) object; it and every tracked descendant are forgotten when RM freed it (RM frees the descendants).
  [[nodiscard]] NvGspRmResult free(uint32_t handle);
  [[nodiscard]] NvGspRmResult control(uint32_t object, uint32_t cmd, ByteView params) { return nv_gsp_rm_control(rpc_, client_, object, cmd, params); }
  // Frees the tracked descendants of `handle` newest first, then `handle` itself (10.6 "Freeing a channel": the engine objects, then the
  // channel). Stops at the first refused free, so that nothing is freed under an object RM still holds.
  [[nodiscard]] NvGspRmResult free_tree(uint32_t handle);
  // Frees every tracked object, newest first, then the client itself (15.1 step 1). Continues past failures and returns the first.
  [[nodiscard]] NvGspRmResult destroy();
  uint64_t tracked_objects() const;
  bool tracks(uint32_t handle) const;

  // 14.3: an event object under the subdevice for `notifier` (handle kEventHandleBase + n), enabled with action REPEAT. `cookie` comes back
  // with every routed event. On a failure *handle is 0, unless enabling it failed and RM then refused to free it: *handle names the object
  // still held, and free_event() retries.
  [[nodiscard]] NvGspRmResult alloc_event(uint32_t notifier, uint64_t cookie, uint32_t* handle);
  // Frees an event object made by alloc_event.
  [[nodiscard]] NvGspRmResult free_event(uint32_t handle);
  // Matches a POST_EVENT to one of this client's event objects (hClient bits 15:0 = this client's index, hEvent = the object). False when it
  // is not this client's or names no live event object of it.
  [[nodiscard]] bool route_event(const NvGspPostEvent& event, NvGspRoutedEvent* out) const;

 private:
  struct Object {
    uint32_t handle = 0, parent = 0, class_id = 0;
  };
  struct EventObject {
    uint32_t handle = 0, notifier = 0;
    uint64_t cookie = 0;
  };
  void forget_locked(uint32_t handle);

  NvGspRpc& rpc_;
  uint32_t client_ = 0;
  mutable kernel::Mutex mutex_;   // guards objects_, events_, next_event_
  List<Object> objects_;
  List<EventObject> events_;
  uint32_t next_event_ = 0;
};

// The NV0000_ALLOC_PARAMETERS of a version (17.2): hClient, processID 0xffffffff, processName, and on 570.144 pOsPidInfo = 0.
[[nodiscard]] bool nv_gsp_client_params(NvGspVersion version, uint32_t client, StringView process_name, ByteBuffer* out);

}  // namespace hardware::nv_gsp
