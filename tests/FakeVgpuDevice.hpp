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

// Host tests only: a model of a virtio-gpu written from docs/Hardware/Virtual/VirtioGpu.md (sections 4-7, 9, 10, 12, 14 and the QEMU error
// table of section 6), not from the unit's code. It has both transports: a virtio-mmio window (mmio()) and a PCI function (pci(), windows
// lent through spaces()), reads the split rings from DmaArena memory, executes the 2D and query commands as QEMU does, writes the responses
// and used entries, and raises its interrupt through a callback.
//
// Assumptions of this model (each a reading of the document; switches where the document leaves room):
//  1. Status: writing 0 resets everything (queues, features, scanouts, resources); `reset_reads` is how many status reads still see the old
//     value after the reset write (a slow reset); `reset_stuck` never lets it read 0.
//  2. FEATURES_OK stays set only if every accepted bit was offered (and `refuse_features_ok` is false); VERSION_1 must be accepted.
//  3. A queue is processed when its notification is written, if `auto_answer`; otherwise the chains wait until answer_pending(). `drop`
//     makes the device never answer.
//  4. Chains: readable descriptors first, then writable ones; the readable bytes are one stream (section 6, "Message Framing"); a descriptor
//     outside DMA memory, a chain longer than the queue, or an indirect descriptor is a device-side error recorded in violations().
//  5. Responses: the error types of the section 6 table that the commands modelled here can produce; a fenced command's response has
//     FLAG_FENCE, the fence_id, ctx_id and (with INFO_RING_IDX) ring_idx of the command.
//  6. Interrupts: InterruptStatus/ISR bit 0 after used entries are written, bit 1 after a configuration change; reading the PCI ISR clears it,
//     writing InterruptACK clears the written bits on MMIO.
//  7. GET_EDID for a scanout beyond num_scanouts answers ERR_INVALID_PARAMETER; GET_CAPSET_INFO beyond num_capsets ERR_INVALID_PARAMETER;
//     GET_CAPSET of an unknown id or a version above max_version ERR_INVALID_PARAMETER (the document does not name these responses).
//  8. TRANSFER_TO_HOST_2D reads each row at backing offset `offset + row * stride` (stride = width x 4 for the 32-bit formats), as QEMU.
//  9. The cursor queue never writes a response.
// 10. Cursor (section 10, QEMU's reading): both cursor commands show the cursor when resource_id is non-zero and hide it when it is 0;
//     UPDATE_CURSOR copies the image of a 64x64 2D resource at that moment (another size keeps the old image); a scanout at or above
//     num_scanouts is ignored.
// 11. RESOURCE_UNREF of a resource that a scanout still shows disables that scanout (QEMU) and is counted in unrefs_while_shown(), since the
//     document's drivers always turn the scanout off first.
// 13. 3D (VIRGL negotiated, else every 0x200-range command is ERR_UNSPEC): CTX_CREATE of an ID in use is ERR_INVALID_CONTEXT_ID, with
//     context_init non-zero but CONTEXT_INIT not accepted ERR_UNSPEC; commands naming a context that does not exist ERR_INVALID_CONTEXT_ID.
//     RESOURCE_CREATE_3D keeps a linear host copy of width x height x max(depth, array_size) texels, 1 byte per texel for target 0
//     (buffer) and 4 otherwise. TRANSFER_TO/FROM_HOST_3D copy the box between that copy and the backing at `offset`, rows `stride` apart
//     (0: width x texel bytes) and layers `layer_stride` apart (0: stride x height); a box outside the resource is
//     ERR_INVALID_PARAMETER. SUBMIT_3D records the stream; as QEMU it answers OK_NODATA whatever the stream says.
// 14. A context's "allocation command" (the model's stand-in for a context type's own, section 9: "the context's command stream has already
//     associated blob_id with an allocation"): a SUBMIT_3D stream of three dwords 0xB10B, blob_id low, blob_id high. HOST3D and
//     HOST3D_GUEST blobs need such a blob_id of their context, or blob_id 0 with MAPPABLE (Venus host shared memory, section 16).
// 15. Blobs: the window of shared memory region 1 is real memory the test provides (shm_base is a host address). MAP_BLOB copies the host
//     blob into the window at `offset` and the window is the blob's storage from then on (guest writes are seen by host_blob_byte());
//     UNMAP_BLOB copies it back. A GUEST blob's storage is its entries.
// 16. Context-type hosts (tests/FakeVgpuNativeHost.hpp): on_submit sees every SUBMIT_3D stream of a context (with the device lock held) and may
//     add blob_ids to the context's allocations; on_blob_created sees every new HOST3D / HOST3D_GUEST blob and refuses it by returning false
//     (ERR_INVALID_PARAMETER). blob_storage_locked() is a host blob's memory as the host sees it (the window while mapped). mapper() also maps
//     the window (map_registers, map_cached, map_uncached) to the test's memory and records which kind was asked for (last_window_map).
//     write_blob_locked() writes into any blob as the host does (a GUEST blob through its entries: the cross-domain rings), and an on_submit
//     that sets refuse_this_submit has that SUBMIT_3D answered ERR_UNSPEC (crosvm reports a context's failure; QEMU does not).
// 12. MSI-X (section 4 "Interrupts", 14): the PCI function has an MSI-X capability (id 0x11) whose table of `msix_entries` entries lies at
//     the start of BAR 1 (QEMU's layout), reached through mapper(). config_msix_vector and queue_msix_vector take an entry number only while
//     MSI-X is enabled in the capability and the number is below the table size; otherwise they read back 0xffff (the device could not use
//     it). With a vector a queue's completions (and the configuration change) send the entry's message (raise_message(data)) instead of
//     setting the ISR bit; a message of a masked entry or a masked function is not sent (counted in masked_messages()).
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Mmio.hpp"
#include "Hardware/RegisterMapper.hpp"

namespace drivertest {

class FakeVgpuDevice {
 public:
  // --- constants of the document (written out here rather than taken from the unit's generated tables)
  static constexpr uint32_t kMagic = 0x74726976;
  static constexpr uint64_t kVersion1 = 1ull << 32, kAccessPlatform = 1ull << 33;
  static constexpr uint64_t kVirgl = 1, kEdid = 2, kUuid = 4, kBlob = 8, kContextInit = 16, kBlobAlignment = 32;
  static constexpr uint8_t kAck = 1, kDriver = 2, kDriverOk = 4, kFeaturesOk = 8, kNeedsReset = 0x40, kFailed = 0x80;
  static constexpr uint32_t kOkNoData = 0x1100, kOkDisplayInfo = 0x1101, kOkCapsetInfo = 0x1102, kOkCapset = 0x1103, kOkEdid = 0x1104;
  static constexpr uint32_t kErrUnspec = 0x1200, kErrOom = 0x1201, kErrScanout = 0x1202, kErrResource = 0x1203, kErrContext = 0x1204,
                            kErrParameter = 0x1205;

  struct Capset {
    uint32_t id = 0, max_version = 0;
    std::vector<uint8_t> data;   // max_size = data.size()
  };
  struct Scanout {
    bool enabled = false;
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> edid;
    uint32_t resource = 0;       // what SET_SCANOUT shows (0: off)
    uint32_t rect[4] = {};
  };
  struct Resource {
    uint32_t format = 0, width = 0, height = 0;
    bool is_3d = false, blob = false;
    uint32_t target = 0, depth = 1, array_size = 1, bind = 0, last_level = 0, nr_samples = 0, flags3d = 0, created_ctx = 0;
    uint32_t blob_mem = 0, blob_flags = 0;
    uint64_t blob_id = 0, blob_size = 0;
    bool mapped = false;
    uint64_t map_offset = 0;
    std::vector<uint8_t> blob_host;                       // a host blob's own memory (HOST3D, HOST3D_GUEST) while not mapped
    std::vector<std::pair<uint64_t, uint32_t>> backing;   // (address, length)
    bool has_backing = false;
    std::vector<uint8_t> host;                            // the host copy, width x height x 4
  };
  struct Flush {
    uint32_t resource, x, y, w, h;
  };
  struct Command {
    uint32_t queue, type, flags;
    uint64_t fence;
    uint32_t ctx;
    uint8_t ring;
    uint32_t response;            // the type answered (0 for the cursor queue)
  };
  struct Context {
    uint32_t capset = 0;
    std::string name;
    std::vector<uint32_t> attached;
    std::vector<uint64_t> allocations;   // blob_ids its streams allocated (assumption 14)
  };
  struct Submit {
    uint32_t ctx, flags, ring;
    uint64_t fence;
    std::vector<uint8_t> stream;
  };
  struct Access {
    std::string window;
    uint64_t offset, value;
    uint8_t bytes;
    bool write;
  };

  static constexpr uint32_t kOkUuid = 0x1105, kOkMapInfo = 0x1106;
  // --- configuration (set before the driver starts)
  uint64_t offered = kVersion1 | kEdid;
  uint32_t mmio_version = 2, device_id = 16;
  uint16_t queue_max[2] = {256, 16};
  uint32_t num_scanouts = 1;
  std::vector<Capset> capsets;
  uint32_t num_capsets_override = ~0u;   // report this many instead of capsets.size()
  uint32_t blob_alignment = 0;
  uint64_t shm_base = 0, shm_length = 0;  // shared memory region 1 (0 length: none)
  bool refuse_features_ok = false;
  bool reset_stuck = false;
  uint32_t reset_reads = 0;
  bool auto_answer = true;
  bool drop = false;                      // never answer
  std::vector<uint32_t> drop_types;       // never answer commands of these types
  bool dead = false;                      // everything reads all-ones
  uint32_t bad_used_id = ~0u;             // write this id into the next used entry (a lying device)
  bool omit_fence_flag = false;           // answer fenced commands without FLAG_FENCE
  uint32_t map_info = 1;                  // what MAP_BLOB answers in map_info (CACHED)
  bool refuse_map = false;                // the renderer cannot map the blob: ERR_UNSPEC (section 6)
  bool uuid_error = false;                // RESOURCE_ASSIGN_UUID answers ERR_UNSPEC
  std::function<void()> raise;            // the interrupt line
  std::function<void(uint32_t data)> raise_message;   // an MSI-X message (the entry's data word: the vector)
  // Assumption 16 (called with the device lock held: they must not call the public accessors).
  std::function<void(uint32_t ctx, uint32_t capset, const Submit& submit, std::vector<uint64_t>& allocations)> on_submit;
  std::function<bool(uint32_t ctx, uint32_t id, const Resource& blob)> on_blob_created;
  enum class MapKind { None, Registers, Cached, Uncached };
  MapKind last_window_map = MapKind::None;
  bool refuse_cached_map = false;
  // A host blob's memory as the host sees it (the window while mapped); nullptr if `id` is not a host blob. Device lock held (hooks only).
  uint8_t* blob_storage_locked(uint32_t id, uint64_t* size) {
    auto it = resources_.find(id);
    if (it == resources_.end() || !it->second.blob || it->second.blob_mem == 1) return nullptr;
    *size = it->second.blob_size;
    return it->second.mapped ? at(shm_base + it->second.map_offset) : it->second.blob_host.data();
  }
  // Set by on_submit (device lock held): this SUBMIT_3D is answered ERR_UNSPEC, as crosvm does when the context refuses the stream.
  bool refuse_this_submit = false;
  // Writes `n` bytes at `offset` of blob `id` as the host does: a GUEST blob through its backing entries, a host blob into its memory (the
  // window while mapped). False if the blob does not exist or the range is not inside it. Device lock held (hooks only).
  bool write_blob_locked(uint32_t id, uint64_t offset, const uint8_t* data, size_t n) {
    auto it = resources_.find(id);
    if (it == resources_.end() || !it->second.blob || offset > it->second.blob_size || n > it->second.blob_size - offset) return false;
    Resource& res = it->second;
    if (res.blob_mem == 1) {
      for (size_t i = 0; i < n; ++i)
        if (!write_backing_byte(res, offset + i, data[i])) return false;
      return true;
    }
    uint8_t* base = res.mapped ? at(shm_base + res.map_offset) : res.blob_host.data();
    memcpy(base + offset, data, n);
    return true;
  }
  // Whether resource `id` is attached to context `ctx`. Device lock held (hooks only).
  bool attached_locked(uint32_t ctx, uint32_t id) {
    auto it = contexts_.find(ctx);
    if (it == contexts_.end()) return false;
    return std::find(it->second.attached.begin(), it->second.attached.end(), id) != it->second.attached.end();
  }
  // A resource as the device knows it (nullptr if none). Device lock held (hooks only).
  const Resource* resource_locked(uint32_t id) {
    auto it = resources_.find(id);
    return it == resources_.end() ? nullptr : &it->second;
  }
  // The same, writable: a renderer model writes a 3D resource's host copy (tests/FakeVgpuVirglHost.hpp). Device lock held (hooks only).
  Resource* resource_mut_locked(uint32_t id) {
    auto it = resources_.find(id);
    return it == resources_.end() ? nullptr : &it->second;
  }
  uint32_t msix_entries = 3;              // MSI-X table size (0: no MSI-X capability)
  bool refuse_queue_vectors = false;      // queue_msix_vector always reads back 0xffff (a device out of vectors)
  std::vector<Scanout> scanouts{16};

  explicit FakeVgpuDevice(DmaArena& memory, EventLog* log = nullptr) : memory_(memory), log_(log), mmio_(*this), common_(*this, "common"),
      notify_(*this, "notify"), isr_(*this, "isr"), device_cfg_(*this, "device"), pci_(*this), spaces_(*this) {
    scanouts[0].enabled = true;
    scanouts[0].width = 1280;
    scanouts[0].height = 800;
  }

  // --- the windows
  hardware::driver::IRegisterSpace& mmio() { return mmio_; }
  const hardware::IPciBus& pci() { return pci_; }
  hardware::driver::IRegisterSpaceSource& spaces() { return spaces_; }
  hardware::PciDeviceInfo pci_info() const { return {{0, 3, 0}, 0x1AF4, 0x1050, 0x03, 0x80, 0}; }
  static constexpr uint64_t kMmioBase = 0x0A00'0000, kMmioBytes = 0x200;
  static constexpr uint64_t kBar4 = 0xFE00'0000, kBar4Bytes = 0x4000, kBar2 = 0x8'0000'0000ull, kBar2Bytes = 0x1000'0000ull;
  // PCI layout knobs (section 4: QEMU's default layout in BAR 4).
  uint32_t notify_multiplier = 4;
  bool pci_capabilities = true;
  bool pci_omit_notify = false;
  uint64_t pci_common_length = 0x1000;
  bool pci_shm = false;                  // a shared memory capability (id 1) in BAR 2
  uint64_t pci_shm_offset = 0, pci_shm_length = 0x100'0000;

  // --- state the tests look at
  struct CursorState {
    uint32_t scanout = 0, resource = 0, hot_x = 0, hot_y = 0;
    int32_t x = 0, y = 0;
    bool visible = false;
    uint32_t updates = 0, moves = 0;
    std::vector<uint8_t> image;   // 64 x 64 x 4 bytes once an image was taken
  };
  CursorState cursor() {
    std::lock_guard<std::mutex> g(mutex_);
    return cursor_;
  }
  uint32_t unrefs_while_shown() {
    std::lock_guard<std::mutex> g(mutex_);
    return unrefs_while_shown_;
  }
  // What scanout s shows (0: nothing) and the rectangle of it.
  uint32_t scanout_resource(uint32_t s) {
    std::lock_guard<std::mutex> g(mutex_);
    return s < scanouts.size() ? scanouts[s].resource : 0;
  }
  std::vector<uint32_t> scanout_rect(uint32_t s) {
    std::lock_guard<std::mutex> g(mutex_);
    if (s >= scanouts.size()) return {};
    return {scanouts[s].rect[0], scanouts[s].rect[1], scanouts[s].rect[2], scanouts[s].rect[3]};
  }
  // The raw bytes of every command of a type, in order (for checking exact layouts).
  std::vector<std::vector<uint8_t>> raw(uint32_t type) {
    std::lock_guard<std::mutex> g(mutex_);
    std::vector<std::vector<uint8_t>> out;
    for (const auto& r : raw_)
      if (r.size() >= 4 && le32(r, 0) == type) out.push_back(r);
    return out;
  }
  uint8_t status() {
    std::lock_guard<std::mutex> g(mutex_);
    return status_;
  }
  uint64_t accepted() {
    std::lock_guard<std::mutex> g(mutex_);
    return driver_features_;
  }
  bool queue_ready(uint32_t q) {
    std::lock_guard<std::mutex> g(mutex_);
    return q < 2 && queues_[q].ready;
  }
  uint16_t queue_size(uint32_t q) {
    std::lock_guard<std::mutex> g(mutex_);
    return q < 2 ? queues_[q].size : 0;
  }
  uint16_t queue_vector(uint32_t q) {
    std::lock_guard<std::mutex> g(mutex_);
    return q < 2 ? queues_[q].vector : 0;
  }
  std::vector<Command> commands() {
    std::lock_guard<std::mutex> g(mutex_);
    return commands_;
  }
  std::vector<uint32_t> command_types() {
    std::lock_guard<std::mutex> g(mutex_);
    std::vector<uint32_t> types;
    for (const Command& c : commands_) types.push_back(c.type);
    return types;
  }
  uint32_t count(uint32_t type) {
    std::lock_guard<std::mutex> g(mutex_);
    uint32_t n = 0;
    for (const Command& c : commands_) n += c.type == type;
    return n;
  }
  std::vector<Access> accesses() {
    std::lock_guard<std::mutex> g(mutex_);
    return accesses_;
  }
  void clear_accesses() {
    std::lock_guard<std::mutex> g(mutex_);
    accesses_.clear();
  }
  std::vector<std::string> violations() {
    std::lock_guard<std::mutex> g(mutex_);
    return violations_;
  }
  std::map<uint32_t, Resource> resources() {
    std::lock_guard<std::mutex> g(mutex_);
    return resources_;
  }
  std::map<uint32_t, Context> contexts() {
    std::lock_guard<std::mutex> g(mutex_);
    return contexts_;
  }
  std::vector<Submit> submits() {
    std::lock_guard<std::mutex> g(mutex_);
    return submits_;
  }
  // Byte `offset` of a blob's host memory (through the window while mapped, the entries for a GUEST blob); -1 if none.
  int host_blob_byte(uint32_t id, uint64_t offset) {
    std::lock_guard<std::mutex> g(mutex_);
    auto it = resources_.find(id);
    if (it == resources_.end() || !it->second.blob || offset >= it->second.blob_size) return -1;
    const Resource& r = it->second;
    if (r.blob_mem == 1) {
      uint8_t v = 0;
      return backing_byte(r, offset, &v) ? v : -1;
    }
    if (r.mapped) return *at(shm_base + r.map_offset + offset);
    return r.blob_host[offset];
  }
  // The 3D host copy of a resource.
  std::vector<uint8_t> host_copy(uint32_t id) {
    std::lock_guard<std::mutex> g(mutex_);
    auto it = resources_.find(id);
    return it == resources_.end() ? std::vector<uint8_t>() : it->second.host;
  }
  void set_host_copy(uint32_t id, const std::vector<uint8_t>& bytes) {
    std::lock_guard<std::mutex> g(mutex_);
    auto it = resources_.find(id);
    if (it != resources_.end() && bytes.size() == it->second.host.size()) it->second.host = bytes;
  }
  std::vector<uint8_t> last_uuid() {
    std::lock_guard<std::mutex> g(mutex_);
    return last_uuid_;
  }
  std::vector<Flush> flushes() {
    std::lock_guard<std::mutex> g(mutex_);
    return flushes_;
  }
  uint32_t resets() {
    std::lock_guard<std::mutex> g(mutex_);
    return resets_;
  }
  uint32_t pending() {
    std::lock_guard<std::mutex> g(mutex_);
    return static_cast<uint32_t>(held_[0].size() + held_[1].size());
  }
  uint32_t events_cleared() {
    std::lock_guard<std::mutex> g(mutex_);
    return events_cleared_;
  }
  uint32_t events_read() {
    std::lock_guard<std::mutex> g(mutex_);
    return events_;
  }
  uint32_t interrupt_status() {
    std::lock_guard<std::mutex> g(mutex_);
    return isr_bits_;
  }
  uint16_t config_vector() {
    std::lock_guard<std::mutex> g(mutex_);
    return config_vector_;
  }
  bool msix_enabled() {
    std::lock_guard<std::mutex> g(mutex_);
    return msix_on_locked();
  }
  uint32_t masked_messages() {
    std::lock_guard<std::mutex> g(mutex_);
    return masked_messages_;
  }
  uint32_t messages_sent() {
    std::lock_guard<std::mutex> g(mutex_);
    return messages_sent_;
  }
  // The register mapper the kernel's PciMsix reaches the table through (BAR 1 only).
  hardware::IRegisterMapper& mapper() { return mapper_; }
  static constexpr uint64_t kBar1 = 0xFE10'0000, kBar1Bytes = 0x1000;

  // Answers every held chain (auto_answer off), then raises the line once.
  void answer_pending() {
    {
      std::lock_guard<std::mutex> g(mutex_);
      for (uint32_t q = 0; q < 2; ++q) {
        for (uint16_t head : held_[q]) (void)complete_locked(q, head);
        held_[q].clear();
      }
    }
    deliver();
  }
  // Answers only the newest held chain of queue q (a device that completes out of order, which virtio allows).
  void answer_last(uint32_t q = 0) {
    {
      std::lock_guard<std::mutex> g(mutex_);
      if (q < 2 && !held_[q].empty()) {
        (void)complete_locked(q, held_[q].back());
        held_[q].pop_back();
      }
    }
    deliver();
  }
  // The host's display changed (section 14): EVENT_DISPLAY, a new configuration generation, the configuration interrupt.
  void display_event() {
    {
      std::lock_guard<std::mutex> g(mutex_);
      events_ |= 1;
      ++generation_;
      signal_locked(config_vector_, 2);
    }
    deliver();
  }
  // The pixel of resource `id` at (x, y) in the host copy (0 if none).
  uint32_t host_pixel(uint32_t id, uint32_t x, uint32_t y) {
    std::lock_guard<std::mutex> g(mutex_);
    auto it = resources_.find(id);
    if (it == resources_.end() || x >= it->second.width || y >= it->second.height) return 0;
    uint32_t v;
    memcpy(&v, &it->second.host[(uint64_t{y} * it->second.width + x) * 4], 4);
    return v;
  }

 private:
  struct Queue {
    uint16_t size = 0, vector = 0xFFFF;
    uint64_t desc = 0, avail = 0, used = 0;
    bool ready = false;
    uint16_t last_avail = 0, used_index = 0;
  };

  // ---------------------------------------------------------------- memory
  bool range_ok(uint64_t address, uint64_t bytes) { return bytes == 0 || memory_.device_range_ok(address, bytes); }
  uint8_t* at(uint64_t address) { return reinterpret_cast<uint8_t*>(address); }
  template <class T>
  T load(uint64_t address) {
    T v;
    memcpy(&v, at(address), sizeof(T));
    return v;
  }
  template <class T>
  void store(uint64_t address, T v) { memcpy(at(address), &v, sizeof(T)); }
  void violation(const std::string& what) { violations_.push_back(what); }

  // ---------------------------------------------------------------- interrupts (mutex_ held, then deliver() without it)
  bool msix_on_locked() const { return msix_entries != 0 && (msix_control_ & 0x8000) != 0; }
  // A source with MSI-X vector `vector` fired; `isr_bit` is its ISR bit for INTx.
  void signal_locked(uint16_t vector, uint32_t isr_bit) {
    if (msix_on_locked() && vector != 0xFFFF) {
      const bool masked = (msix_control_ & 0x4000) != 0 || vector >= msix_entries || (table_word(vector, 12) & 1) != 0;
      if (masked) {
        ++masked_messages_;
        return;
      }
      pending_messages_.push_back(table_word(vector, 8));
      return;
    }
    isr_bits_ |= isr_bit;
    pending_intx_ = true;
  }
  uint32_t table_word(uint32_t entry, uint32_t offset) const {
    uint32_t v;
    memcpy(&v, &msix_table_[entry * 16 + offset], 4);
    return v;
  }
  void deliver() {
    std::vector<uint32_t> messages;
    bool intx;
    {
      std::lock_guard<std::mutex> g(mutex_);
      messages.swap(pending_messages_);
      intx = pending_intx_;
      pending_intx_ = false;
      messages_sent_ += static_cast<uint32_t>(messages.size());
    }
    for (uint32_t data : messages)
      if (raise_message) raise_message(data);
    if (intx && raise) raise();
  }
  // A vector the device takes: an entry of an enabled table, or none.
  uint16_t accept_vector_locked(uint32_t v) const { return v == 0xFFFF || (msix_on_locked() && v < msix_entries) ? static_cast<uint16_t>(v) : 0xFFFF; }

  // ---------------------------------------------------------------- transport state machine (mutex_ held)
  void reset_locked() {
    ++resets_;
    status_ = 0;
    reset_left_ = reset_reads;
    driver_features_ = 0;
    for (Queue& q : queues_) q = Queue();
    held_[0].clear();
    held_[1].clear();
    resources_.clear();
    contexts_.clear();
    config_vector_ = 0xFFFF;
    for (Scanout& s : scanouts) s.resource = 0;
    cursor_.visible = false;
    cursor_.resource = 0;
    isr_bits_ = 0;
    events_ = 0;
  }
  uint8_t read_status_locked() {
    if (reset_stuck) return status_ | kAck;
    if (reset_left_ > 0) {
      --reset_left_;
      return 0x80 | kAck;   // still the old value
    }
    return status_;
  }
  void write_status_locked(uint8_t v) {
    if (v == 0) return reset_locked();
    if ((v & kFeaturesOk) && !(status_ & kFeaturesOk)) {
      const bool offered_all = (driver_features_ & ~offered) == 0;
      if (refuse_features_ok || !offered_all || !(driver_features_ & kVersion1)) v &= ~kFeaturesOk;
    }
    if ((status_ & ~v) != 0 && v != 0) violation("status bits cleared without a reset");
    status_ = v;
  }
  uint32_t config_read_locked(uint64_t offset) {
    const uint32_t ncap = num_capsets_override != ~0u ? num_capsets_override : static_cast<uint32_t>(capsets.size());
    switch (offset) {
      case 0x00: return events_;
      case 0x04: return 0;
      case 0x08: return num_scanouts;
      case 0x0C: return ncap;
      case 0x10: return blob_alignment;
    }
    return 0;
  }
  void config_write_locked(uint64_t offset, uint32_t v) {
    if (offset == 0x04) {
      events_ &= ~v;
      events_cleared_ |= v;
    } else {
      violation("write to read-only configuration field");
    }
  }
  // Takes new available entries of queue q.
  bool notify_locked(uint32_t q) {
    if (q >= 2 || !queues_[q].ready) {
      violation("notify of a queue that is not ready");
      return false;
    }
    Queue& queue = queues_[q];
    const uint16_t avail_idx = load<uint16_t>(queue.avail + 2);
    bool any = false;
    while (queue.last_avail != avail_idx) {
      const uint16_t head = load<uint16_t>(queue.avail + 4 + 2ull * (queue.last_avail % queue.size));
      ++queue.last_avail;
      if (drop || dropped_type(q, head)) continue;
      if (!auto_answer) {
        held_[q].push_back(head);
        continue;
      }
      any |= complete_locked(q, head);
    }
    return any;
  }
  // Whether the chain's command type is one of drop_types (the type is the first 4 bytes of the first descriptor).
  bool dropped_type(uint32_t q, uint16_t head) {
    if (drop_types.empty() || head >= queues_[q].size) return false;
    const uint64_t d = queues_[q].desc + 16ull * head;
    const uint64_t address = load<uint64_t>(d);
    if (load<uint32_t>(d + 8) < 4 || !range_ok(address, 4)) return false;
    const uint32_t type = load<uint32_t>(address);
    for (uint32_t t : drop_types)
      if (t == type) return true;
    return false;
  }
  // Executes one chain and writes its used entry; true if an entry was written.
  bool complete_locked(uint32_t q, uint16_t head) {
    Queue& queue = queues_[q];
    std::vector<uint8_t> request;
    std::vector<std::pair<uint64_t, uint32_t>> writable;
    uint16_t index = head;
    for (uint32_t n = 0;; ++n) {
      if (index >= queue.size || n >= queue.size) {
        violation("descriptor chain out of the table");
        return false;
      }
      const uint64_t d = queue.desc + 16ull * index;
      const uint64_t address = load<uint64_t>(d);
      const uint32_t length = load<uint32_t>(d + 8);
      const uint16_t flags = load<uint16_t>(d + 12);
      const uint16_t next = load<uint16_t>(d + 14);
      if (flags & 4) violation("indirect descriptor (not negotiated)");
      if (!range_ok(address, length)) {
        violation("descriptor outside DMA memory");
        return false;
      }
      if (flags & 2) {
        writable.push_back({address, length});
      } else {
        if (!writable.empty()) violation("readable descriptor after a writable one");
        request.insert(request.end(), at(address), at(address) + length);
      }
      if (!(flags & 1)) break;
      index = next;
    }
    std::vector<uint8_t> response = execute_locked(q, request);
    if (q == 1) response.clear();   // assumption 9
    uint32_t written = 0;
    for (auto [address, length] : writable) {
      const uint32_t n = std::min<uint32_t>(length, static_cast<uint32_t>(response.size() - written));
      if (n) memcpy(at(address), response.data() + written, n);
      written += n;
      if (written == response.size()) break;
    }
    if (written < response.size() && q == 0) violation("response buffer too small");
    const uint64_t entry = queue.used + 4 + 8ull * (queue.used_index % queue.size);
    uint32_t id = head;
    if (bad_used_id != ~0u) {
      id = bad_used_id;
      bad_used_id = ~0u;
    }
    store<uint32_t>(entry, id);
    store<uint32_t>(entry + 4, written);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    ++queue.used_index;
    store<uint16_t>(queue.used + 2, queue.used_index);
    signal_locked(queue.vector, 1);
    return true;
  }

  // ---------------------------------------------------------------- commands
  static uint32_t le32(const std::vector<uint8_t>& b, size_t o) {
    uint32_t v = 0;
    if (o + 4 <= b.size()) memcpy(&v, &b[o], 4);
    return v;
  }
  static uint64_t le64(const std::vector<uint8_t>& b, size_t o) {
    uint64_t v = 0;
    if (o + 8 <= b.size()) memcpy(&v, &b[o], 8);
    return v;
  }
  static void put32(std::vector<uint8_t>& b, size_t o, uint32_t v) {
    if (b.size() < o + 4) b.resize(o + 4);
    memcpy(&b[o], &v, 4);
  }
  static void put64(std::vector<uint8_t>& b, size_t o, uint64_t v) {
    if (b.size() < o + 8) b.resize(o + 8);
    memcpy(&b[o], &v, 8);
  }
  std::vector<uint8_t> header(uint32_t type, const std::vector<uint8_t>& request, size_t bytes = 24) {
    std::vector<uint8_t> r(bytes, 0);
    put32(r, 0, type);
    const uint32_t flags = le32(request, 4);
    if ((flags & 1) && !omit_fence_flag) {
      put32(r, 4, flags & 3);
      put64(r, 8, le64(request, 8));
      put32(r, 16, le32(request, 16));
      r[20] = request.size() > 20 ? request[20] : 0;
    }
    return r;
  }
  static bool format_known(uint32_t f) { return f == 1 || f == 2 || f == 3 || f == 4 || f == 67 || f == 68 || f == 121 || f == 134; }

  std::vector<uint8_t> execute_locked(uint32_t q, const std::vector<uint8_t>& r) {
    const uint32_t type = le32(r, 0);
    Command record{q, type, le32(r, 4), le64(r, 8), le32(r, 16), static_cast<uint8_t>(r.size() > 20 ? r[20] : 0), 0};
    raw_.push_back(r);
    std::vector<uint8_t> response = q == 1 ? cursor_locked(r) : control_locked(r);
    record.response = q == 1 ? 0 : le32(response, 0);
    commands_.push_back(record);
    if (log_) log_->add("vgpu cmd 0x" + hex(type) + " -> 0x" + hex(record.response));
    return response;
  }
  static std::string hex(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "%x", v);
    return b;
  }
  std::vector<uint8_t> cursor_locked(const std::vector<uint8_t>& r) {
    const uint32_t type = le32(r, 0);
    if (r.size() < 56) violation("short cursor command");
    if (type != 0x300 && type != 0x301) violation("non-cursor command on the cursor queue");
    if (r.size() < 56) return {};
    const uint32_t scanout = le32(r, 0x18);
    if (scanout >= num_scanouts) return {};   // ignored (assumption 10)
    cursor_.scanout = scanout;
    cursor_.x = static_cast<int32_t>(le32(r, 0x1C));
    cursor_.y = static_cast<int32_t>(le32(r, 0x20));
    cursor_.resource = le32(r, 0x28);
    cursor_.visible = cursor_.resource != 0;
    if (type == 0x300) {
      ++cursor_.updates;
      cursor_.hot_x = le32(r, 0x2C);
      cursor_.hot_y = le32(r, 0x30);
      auto it = resources_.find(cursor_.resource);
      if (it != resources_.end() && it->second.width == 64 && it->second.height == 64) cursor_.image = it->second.host;
    } else {
      ++cursor_.moves;
    }
    return {};
  }
  std::vector<uint8_t> control_locked(const std::vector<uint8_t>& r) {
    const uint32_t type = le32(r, 0);
    auto need = [&](size_t bytes) { return r.size() >= bytes; };
    switch (type) {
      case 0x100: {   // GET_DISPLAY_INFO
        if (!need(24)) return header(kErrParameter, r);
        std::vector<uint8_t> out = header(kOkDisplayInfo, r, 408);
        for (uint32_t s = 0; s < num_scanouts && s < 16; ++s) {
          put32(out, 24 + 24 * s + 8, scanouts[s].enabled ? scanouts[s].width : 0);
          put32(out, 24 + 24 * s + 12, scanouts[s].enabled ? scanouts[s].height : 0);
          put32(out, 24 + 24 * s + 16, scanouts[s].enabled ? 1 : 0);
        }
        return out;
      }
      case 0x10A: {   // GET_EDID
        if (!need(32) || !(driver_features_ & kEdid)) return header(need(32) ? kErrUnspec : kErrParameter, r);
        const uint32_t s = le32(r, 24);
        if (s >= num_scanouts) return header(kErrParameter, r);
        std::vector<uint8_t> out = header(kOkEdid, r, 1056);
        put32(out, 24, static_cast<uint32_t>(scanouts[s].edid.size()));
        if (!scanouts[s].edid.empty()) memcpy(&out[32], scanouts[s].edid.data(), std::min<size_t>(1024, scanouts[s].edid.size()));
        return out;
      }
      case 0x108: {   // GET_CAPSET_INFO
        if (!need(32)) return header(kErrParameter, r);
        const uint32_t i = le32(r, 24);
        if (i >= capsets.size()) return header(kErrParameter, r);
        std::vector<uint8_t> out = header(kOkCapsetInfo, r, 40);
        put32(out, 24, capsets[i].id);
        put32(out, 28, capsets[i].max_version);
        put32(out, 32, static_cast<uint32_t>(capsets[i].data.size()));
        return out;
      }
      case 0x109: {   // GET_CAPSET
        if (!need(32)) return header(kErrParameter, r);
        for (const Capset& c : capsets) {
          if (c.id != le32(r, 24)) continue;
          if (le32(r, 28) > c.max_version) return header(kErrParameter, r);
          std::vector<uint8_t> out = header(kOkCapset, r, 24 + c.data.size());
          if (!c.data.empty()) memcpy(&out[24], c.data.data(), c.data.size());
          return out;
        }
        return header(kErrParameter, r);
      }
      case 0x101: {   // RESOURCE_CREATE_2D
        if (!need(40)) return header(kErrParameter, r);
        const uint32_t id = le32(r, 24), format = le32(r, 28), w = le32(r, 32), h = le32(r, 36);
        if (id == 0 || resources_.count(id)) return header(kErrResource, r);
        if (!format_known(format)) return header(kErrParameter, r);
        if (w == 0 || h == 0 || uint64_t{w} * h * 4 > (256ull << 20)) return header(kErrOom, r);
        Resource res;
        res.format = format;
        res.width = w;
        res.height = h;
        res.host.assign(uint64_t{w} * h * 4, 0);
        resources_[id] = std::move(res);
        return header(kOkNoData, r);
      }
      case 0x102: {   // RESOURCE_UNREF
        if (!need(32)) return header(kErrParameter, r);
        const uint32_t id = le32(r, 24);
        if (!resources_.count(id)) return header(kErrResource, r);
        if (resources_[id].mapped) violation("RESOURCE_UNREF of a mapped blob (UNMAP_BLOB first, section 9)");
        resources_.erase(id);
        for (Scanout& s : scanouts) {
          if (s.resource != id) continue;
          s.resource = 0;   // QEMU disables every scanout that shows it
          ++unrefs_while_shown_;
        }
        return header(kOkNoData, r);
      }
      case 0x103: {   // SET_SCANOUT
        if (!need(48)) return header(kErrParameter, r);
        const uint32_t x = le32(r, 24), y = le32(r, 28), w = le32(r, 32), h = le32(r, 36), s = le32(r, 40), id = le32(r, 44);
        if (s >= num_scanouts) return header(kErrScanout, r);
        if (id == 0) {
          scanouts[s].resource = 0;
          return header(kOkNoData, r);
        }
        auto it = resources_.find(id);
        if (it == resources_.end() || it->second.blob) return header(kErrResource, r);
        if (w < 16 || h < 16 || x > it->second.width || w > it->second.width - x || y > it->second.height || h > it->second.height - y)
          return header(kErrParameter, r);
        scanouts[s].resource = id;
        scanouts[s].rect[0] = x, scanouts[s].rect[1] = y, scanouts[s].rect[2] = w, scanouts[s].rect[3] = h;
        return header(kOkNoData, r);
      }
      case 0x104: {   // RESOURCE_FLUSH
        if (!need(48)) return header(kErrParameter, r);
        const uint32_t x = le32(r, 24), y = le32(r, 28), w = le32(r, 32), h = le32(r, 36), id = le32(r, 40);
        auto it = resources_.find(id);
        if (it == resources_.end()) return header(kErrResource, r);
        if (it->second.blob) {   // a blob has no size of its own: the rectangle must meet a scanout that shows it
          bool meets = false;
          for (uint32_t i = 0; i < num_scanouts; ++i) {
            const Scanout& sc = scanouts[i];
            meets |= sc.resource == id && x < sc.rect[0] + sc.rect[2] && sc.rect[0] < x + w && y < sc.rect[1] + sc.rect[3] && sc.rect[1] < y + h;
          }
          if (!meets) return header(kErrParameter, r);
          flushes_.push_back({id, x, y, w, h});
          return header(kOkNoData, r);
        }
        if (x > it->second.width || w > it->second.width - x || y > it->second.height || h > it->second.height - y) return header(kErrParameter, r);
        flushes_.push_back({id, x, y, w, h});
        return header(kOkNoData, r);
      }
      case 0x105: {   // TRANSFER_TO_HOST_2D
        if (!need(56)) return header(kErrParameter, r);
        const uint32_t x = le32(r, 24), y = le32(r, 28), w = le32(r, 32), h = le32(r, 36), id = le32(r, 48);
        const uint64_t offset = le64(r, 40);
        auto it = resources_.find(id);
        if (it == resources_.end() || !it->second.has_backing || it->second.blob) return header(kErrResource, r);
        Resource& res = it->second;
        if (x > res.width || w > res.width - x || y > res.height || h > res.height - y) return header(kErrParameter, r);
        const uint64_t stride = uint64_t{res.width} * 4;
        for (uint32_t row = 0; row < h; ++row) {
          for (uint64_t b = 0; b < uint64_t{w} * 4; ++b) {
            uint8_t value = 0;
            if (!backing_byte(res, offset + row * stride + b, &value)) violation("transfer reads beyond the backing");
            res.host[(uint64_t{y + row} * res.width + x) * 4 + b] = value;
          }
        }
        return header(kOkNoData, r);
      }
      case 0x106: {   // RESOURCE_ATTACH_BACKING
        if (!need(32)) return header(kErrParameter, r);
        const uint32_t id = le32(r, 24), n = le32(r, 28);
        auto it = resources_.find(id);
        if (it == resources_.end()) return header(kErrResource, r);
        if (it->second.has_backing || n > 16384 || r.size() < 32 + 16ull * n) return header(kErrUnspec, r);
        it->second.backing.clear();
        for (uint32_t i = 0; i < n; ++i) {
          const uint64_t address = le64(r, 32 + 16ull * i);
          const uint32_t length = le32(r, 32 + 16ull * i + 8);
          if (!range_ok(address, length)) violation("backing entry outside DMA memory");
          it->second.backing.push_back({address, length});
        }
        it->second.has_backing = true;
        return header(kOkNoData, r);
      }
      case 0x107: {   // RESOURCE_DETACH_BACKING
        if (!need(32)) return header(kErrParameter, r);
        auto it = resources_.find(le32(r, 24));
        if (it == resources_.end()) return header(kErrResource, r);
        it->second.backing.clear();
        it->second.has_backing = false;
        return header(kOkNoData, r);
      }
      case 0x10B: {   // RESOURCE_ASSIGN_UUID
        if (!need(32)) return header(kErrParameter, r);
        if (!resources_.count(le32(r, 24))) return header(kErrResource, r);
        if (uuid_error || !(driver_features_ & kUuid)) return header(kErrUnspec, r);
        std::vector<uint8_t> out = header(kOkUuid, r, 40);
        for (uint32_t i = 0; i < 16; ++i) out[24 + i] = static_cast<uint8_t>(0xA0 + le32(r, 24) + i);
        last_uuid_.assign(out.begin() + 24, out.end());
        return out;
      }
      case 0x10C: return create_blob_locked(r);
      case 0x10D: return set_scanout_blob_locked(r);
      default:
        if (type >= 0x200 && type <= 0x209) {
          if (type == 0x208 || type == 0x209) {   // MAP/UNMAP_BLOB: blob commands (section 6)
            if (!(driver_features_ & kBlob)) return header(kErrParameter, r);
            return type == 0x208 ? map_blob_locked(r) : unmap_blob_locked(r);
          }
          if (!(driver_features_ & kVirgl)) return header(kErrUnspec, r);
          return command_3d_locked(r);
        }
        return header(kErrUnspec, r);
    }
  }
  // ---------------------------------------------------------------- 3D and blobs (assumptions 13-15)
  std::vector<uint8_t> command_3d_locked(const std::vector<uint8_t>& r) {
    const uint32_t type = le32(r, 0), ctx = le32(r, 16);
    auto need = [&](size_t bytes) { return r.size() >= bytes; };
    if (type == 0x200) {   // CTX_CREATE
      if (!need(96)) return header(kErrParameter, r);
      if (ctx == 0 || contexts_.count(ctx)) return header(kErrContext, r);
      const uint32_t nlen = le32(r, 24), init = le32(r, 28);
      if (init != 0 && !(driver_features_ & kContextInit)) return header(kErrUnspec, r);
      if (nlen > 64) return header(kErrParameter, r);
      Context c;
      c.capset = init & 0xFF;
      c.name.assign(reinterpret_cast<const char*>(&r[32]), nlen);
      contexts_[ctx] = c;
      return header(kOkNoData, r);
    }
    auto it = contexts_.find(ctx);
    if (it == contexts_.end() && type != 0x204) return header(kErrContext, r);
    switch (type) {
      case 0x201:   // CTX_DESTROY
        contexts_.erase(it);
        return header(kOkNoData, r);
      case 0x202:
      case 0x203: {   // CTX_ATTACH / DETACH_RESOURCE
        if (!need(32)) return header(kErrParameter, r);
        const uint32_t id = le32(r, 24);
        if (!resources_.count(id)) return header(kErrResource, r);
        std::vector<uint32_t>& a = it->second.attached;
        if (type == 0x202) {
          if (std::find(a.begin(), a.end(), id) == a.end()) a.push_back(id);
        } else {
          a.erase(std::remove(a.begin(), a.end(), id), a.end());
        }
        return header(kOkNoData, r);
      }
      case 0x204: {   // RESOURCE_CREATE_3D (no context needed)
        if (!need(72)) return header(kErrParameter, r);
        const uint32_t id = le32(r, 24);
        if (id == 0 || resources_.count(id)) return header(kErrResource, r);
        Resource res;
        res.is_3d = true;
        res.target = le32(r, 28);
        res.format = le32(r, 32);
        res.bind = le32(r, 36);
        res.width = le32(r, 40);
        res.height = le32(r, 44);
        res.depth = le32(r, 48);
        res.array_size = le32(r, 52);
        res.last_level = le32(r, 56);
        res.nr_samples = le32(r, 60);
        res.flags3d = le32(r, 64);
        res.created_ctx = ctx;
        const uint64_t texels = uint64_t{res.width} * res.height * std::max(res.depth, res.array_size);
        if (res.target > 8 || texels == 0 || texels * texel_bytes(res) > (256ull << 20)) return header(kErrParameter, r);
        res.host.assign(texels * texel_bytes(res), 0);
        resources_[id] = std::move(res);
        return header(kOkNoData, r);
      }
      case 0x205:
      case 0x206: {   // TRANSFER_TO_HOST_3D / TRANSFER_FROM_HOST_3D
        if (!need(72)) return header(kErrParameter, r);
        auto rt = resources_.find(le32(r, 56));
        if (rt == resources_.end() || !rt->second.is_3d || !rt->second.has_backing) return header(kErrResource, r);
        Resource& res = rt->second;
        const uint32_t x = le32(r, 24), y = le32(r, 28), z = le32(r, 32), w = le32(r, 36), h = le32(r, 40), d = le32(r, 44);
        const uint64_t offset = le64(r, 48);
        const uint32_t tb = texel_bytes(res);
        const uint64_t stride = le32(r, 64) ? le32(r, 64) : uint64_t{res.width} * tb;
        const uint64_t layer = le32(r, 68) ? le32(r, 68) : stride * res.height;
        const uint32_t layers = std::max(res.depth, res.array_size);
        if (x > res.width || w > res.width - x || y > res.height || h > res.height - y || z > layers || d > layers - z) return header(kErrParameter, r);
        for (uint32_t k = 0; k < d; ++k)
          for (uint32_t row = 0; row < h; ++row)
            for (uint64_t b = 0; b < uint64_t{w} * tb; ++b) {
              const uint64_t host_at = ((uint64_t{z + k} * res.height + y + row) * res.width + x) * tb + b;
              const uint64_t guest_at = offset + k * layer + row * stride + b;
              if (type == 0x205) {
                uint8_t v = 0;
                if (!backing_byte(res, guest_at, &v)) violation("3D transfer reads beyond the backing");
                res.host[host_at] = v;
              } else if (!write_backing_byte(res, guest_at, res.host[host_at])) {
                violation("3D transfer writes beyond the backing");
              }
            }
        return header(kOkNoData, r);
      }
      case 0x207: {   // SUBMIT_3D
        if (!need(32)) return header(kErrParameter, r);
        const uint32_t size = le32(r, 24);
        if (size > (4u << 20) || r.size() < 32ull + size) return header(kErrParameter, r);
        Submit sub{ctx, le32(r, 4), static_cast<uint32_t>(r[20]), le64(r, 8), std::vector<uint8_t>(r.begin() + 32, r.begin() + 32 + size)};
        if (size == 12 && le32(r, 32) == 0xB10B) it->second.allocations.push_back(le64(r, 36));
        if (on_submit) on_submit(ctx, it->second.capset, sub, it->second.allocations);
        submits_.push_back(std::move(sub));
        if (refuse_this_submit) {   // a host that reports the renderer's failure (crosvm, section 6)
          refuse_this_submit = false;
          return header(kErrUnspec, r);
        }
        return header(kOkNoData, r);   // QEMU ignores the renderer's result (section 6)
      }
    }
    return header(kErrUnspec, r);
  }
  static uint32_t texel_bytes(const Resource& r) { return r.target == 0 ? 1 : 4; }
  bool write_backing_byte(const Resource& res, uint64_t offset, uint8_t value) {
    for (auto [address, length] : res.backing) {
      if (offset < length) {
        *at(address + offset) = value;
        return true;
      }
      offset -= length;
    }
    return false;
  }
  std::vector<uint8_t> create_blob_locked(const std::vector<uint8_t>& r) {
    if (!(driver_features_ & kBlob)) return header(kErrParameter, r);
    if (r.size() < 56) return header(kErrParameter, r);
    const uint32_t id = le32(r, 24), mem = le32(r, 28), flags = le32(r, 32), n = le32(r, 36), ctx = le32(r, 16);
    const uint64_t blob_id = le64(r, 40), size = le64(r, 48);
    if (id == 0 || resources_.count(id)) return header(kErrResource, r);
    if (!(driver_features_ & kVirgl) && mem != 1 && flags != 2) return header(kErrParameter, r);
    if (mem < 1 || mem > 3 || size == 0) return header(kErrParameter, r);
    if (n > 16384 || r.size() < 56 + 16ull * n) return header(kErrUnspec, r);
    Resource res;
    res.blob = true;
    res.blob_mem = mem;
    res.blob_flags = flags;
    res.blob_id = blob_id;
    res.blob_size = size;
    uint64_t covered = 0;
    for (uint32_t i = 0; i < n; ++i) {
      const uint64_t address = le64(r, 56 + 16ull * i);
      const uint32_t length = le32(r, 56 + 16ull * i + 8);
      if (!range_ok(address, length)) violation("blob entry outside DMA memory");
      res.backing.push_back({address, length});
      covered += length;
    }
    res.has_backing = n > 0;
    if ((mem == 1 || mem == 3) && covered < size) return header(kErrParameter, r);
    if (mem == 1 && blob_id != 0) return header(kErrParameter, r);
    if (mem != 1) {
      auto it = contexts_.find(ctx);
      if (it == contexts_.end()) return header(kErrContext, r);
      const bool shared_memory = blob_id == 0 && (flags & 1);
      const auto& a = it->second.allocations;
      if (!shared_memory && std::find(a.begin(), a.end(), blob_id) == a.end()) return header(kErrParameter, r);
      res.blob_host.assign(size, 0);
    }
    resources_[id] = std::move(res);
    if (mem != 1 && on_blob_created && !on_blob_created(ctx, id, resources_[id])) {
      resources_.erase(id);
      return header(kErrParameter, r);
    }
    return header(kOkNoData, r);
  }
  std::vector<uint8_t> map_blob_locked(const std::vector<uint8_t>& r) {
    if (r.size() < 40) return header(kErrParameter, r);
    auto it = resources_.find(le32(r, 24));
    if (it == resources_.end() || !it->second.blob) return header(kErrResource, r);
    Resource& res = it->second;
    const uint64_t offset = le64(r, 32);
    if (offset > shm_length || res.blob_size > shm_length - offset) return header(kErrParameter, r);
    if (refuse_map || res.blob_mem == 1 || !(res.blob_flags & 1) || res.mapped) return header(kErrUnspec, r);
    if (blob_alignment && (offset % blob_alignment)) violation("MAP_BLOB offset not a multiple of blob_alignment");
    memcpy(at(shm_base + offset), res.blob_host.data(), res.blob_size);
    res.mapped = true;
    res.map_offset = offset;
    std::vector<uint8_t> out = header(kOkMapInfo, r, 32);
    put32(out, 24, map_info);
    return out;
  }
  std::vector<uint8_t> unmap_blob_locked(const std::vector<uint8_t>& r) {
    if (r.size() < 32) return header(kErrParameter, r);
    auto it = resources_.find(le32(r, 24));
    if (it == resources_.end() || !it->second.blob) return header(kErrResource, r);
    Resource& res = it->second;
    if (!res.mapped) return header(kErrUnspec, r);
    memcpy(res.blob_host.data(), at(shm_base + res.map_offset), res.blob_size);
    res.mapped = false;
    return header(kOkNoData, r);
  }
  std::vector<uint8_t> set_scanout_blob_locked(const std::vector<uint8_t>& r) {
    if (!(driver_features_ & kBlob)) return header(kErrParameter, r);
    if (r.size() < 96) return header(kErrParameter, r);
    const uint32_t x = le32(r, 24), y = le32(r, 28), w = le32(r, 32), h = le32(r, 36), s = le32(r, 40), id = le32(r, 44);
    const uint32_t width = le32(r, 48), height = le32(r, 52), format = le32(r, 56), stride = le32(r, 64), offset = le32(r, 80);
    if (s >= num_scanouts) return header(kErrScanout, r);
    if (id == 0) {
      scanouts[s].resource = 0;
      return header(kOkNoData, r);
    }
    auto it = resources_.find(id);
    if (it == resources_.end() || !it->second.blob || (it->second.blob_mem == 1 && !it->second.has_backing)) return header(kErrResource, r);
    if (!format_known(format) || stride < uint64_t{width} * 4 || stride > 0x7FFFFFFFu) return header(kErrParameter, r);
    if (height == 0 || uint64_t{offset} + uint64_t{stride} * (height - 1) + uint64_t{width} * 4 > it->second.blob_size) return header(kErrParameter, r);
    if (w < 16 || h < 16 || x > width || w > width - x || y > height || h > height - y) return header(kErrParameter, r);
    scanouts[s].resource = id;
    scanouts[s].rect[0] = x, scanouts[s].rect[1] = y, scanouts[s].rect[2] = w, scanouts[s].rect[3] = h;
    return header(kOkNoData, r);
  }
  bool backing_byte(const Resource& res, uint64_t offset, uint8_t* out) {
    for (auto [address, length] : res.backing) {
      if (offset < length) {
        *out = *at(address + offset);
        return true;
      }
      offset -= length;
    }
    return false;
  }

  // ---------------------------------------------------------------- windows
  void log_access(const char* window, uint64_t offset, uint8_t bytes, uint64_t value, bool write) {
    accesses_.push_back({window, offset, value, bytes, write});
  }
  class MmioWindow final : public hardware::driver::IRegisterSpace {
   public:
    explicit MmioWindow(FakeVgpuDevice& d) : d_(d) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      std::lock_guard<std::mutex> g(d_.mutex_);
      if (d_.dead) return ~uint64_t{0} >> (64 - 8 * bytes);
      if (bytes != 4) d_.violation("MMIO access not 32 bits");
      uint64_t v = 0;
      Queue& q = d_.queues_[d_.queue_sel_ < 2 ? d_.queue_sel_ : 0];
      const bool valid_q = d_.queue_sel_ < 2;
      switch (offset) {
        case 0x000: v = kMagic; break;
        case 0x004: v = d_.mmio_version; break;
        case 0x008: v = d_.device_id; break;
        case 0x00C: v = 0x554D4551; break;
        case 0x010: v = d_.features_sel_ == 0 ? static_cast<uint32_t>(d_.offered) : d_.features_sel_ == 1 ? static_cast<uint32_t>(d_.offered >> 32) : 0; break;
        case 0x034: v = valid_q ? d_.queue_max[d_.queue_sel_] : 0; break;
        case 0x044: v = valid_q && q.ready; break;
        case 0x060: v = d_.isr_bits_; break;
        case 0x070: v = d_.read_status_locked(); break;
        case 0x0B0: v = d_.shm_sel_ == 1 && d_.shm_length ? static_cast<uint32_t>(d_.shm_length) : 0xFFFFFFFFu; break;
        case 0x0B4: v = d_.shm_sel_ == 1 && d_.shm_length ? static_cast<uint32_t>(d_.shm_length >> 32) : 0xFFFFFFFFu; break;
        case 0x0B8: v = d_.shm_sel_ == 1 ? static_cast<uint32_t>(d_.shm_base) : 0; break;
        case 0x0BC: v = d_.shm_sel_ == 1 ? static_cast<uint32_t>(d_.shm_base >> 32) : 0; break;
        case 0x0FC: v = d_.generation_; break;
        default:
          if (offset >= 0x100) v = d_.config_read_locked(offset - 0x100);
          else d_.violation("MMIO read of a write-only or unknown register");
      }
      d_.log_access("mmio", offset, bytes, v, false);
      return v;
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      bool raise = false;
      {
        std::lock_guard<std::mutex> g(d_.mutex_);
        if (d_.dead) return;
        if (bytes != 4) d_.violation("MMIO access not 32 bits");
        d_.log_access("mmio", offset, bytes, value, true);
        const uint32_t v = static_cast<uint32_t>(value);
        Queue* q = d_.queue_sel_ < 2 ? &d_.queues_[d_.queue_sel_] : nullptr;
        auto queue_field = [&](auto apply) {
          if (!q) return d_.violation("queue register with no queue selected");
          if (q->ready) return d_.violation("queue register written while the queue is live");
          apply(*q);
        };
        switch (offset) {
          case 0x014: d_.features_sel_ = v; break;
          case 0x020:
            if (d_.driver_sel_ == 0) d_.driver_features_ = (d_.driver_features_ & ~0xFFFFFFFFull) | v;
            else if (d_.driver_sel_ == 1) d_.driver_features_ = (d_.driver_features_ & 0xFFFFFFFFull) | (uint64_t{v} << 32);
            break;
          case 0x024: d_.driver_sel_ = v; break;
          case 0x030: d_.queue_sel_ = v; break;
          case 0x038: queue_field([&](Queue& x) { if (v == 0 || v > d_.queue_max[d_.queue_sel_]) d_.violation("QueueNum out of range"); x.size = static_cast<uint16_t>(v); }); break;
          case 0x044:
            if (!q) break;
            if (v == 1 && !q->ready) {
              if (q->size == 0 || (q->desc & 15) || (q->avail & 1) || (q->used & 3)) d_.violation("queue enabled with bad size or alignment");
              q->ready = true;
            } else if (v == 0) q->ready = false;
            break;
          case 0x050: raise = d_.notify_locked(v); break;
          case 0x064: d_.isr_bits_ &= ~v; break;
          case 0x070: d_.write_status_locked(static_cast<uint8_t>(v)); break;
          case 0x080: queue_field([&](Queue& x) { x.desc = (x.desc & ~0xFFFFFFFFull) | v; }); break;
          case 0x084: queue_field([&](Queue& x) { x.desc = (x.desc & 0xFFFFFFFFull) | (uint64_t{v} << 32); }); break;
          case 0x090: queue_field([&](Queue& x) { x.avail = (x.avail & ~0xFFFFFFFFull) | v; }); break;
          case 0x094: queue_field([&](Queue& x) { x.avail = (x.avail & 0xFFFFFFFFull) | (uint64_t{v} << 32); }); break;
          case 0x0A0: queue_field([&](Queue& x) { x.used = (x.used & ~0xFFFFFFFFull) | v; }); break;
          case 0x0A4: queue_field([&](Queue& x) { x.used = (x.used & 0xFFFFFFFFull) | (uint64_t{v} << 32); }); break;
          case 0x0AC: d_.shm_sel_ = v; break;
          default:
            if (offset >= 0x100) d_.config_write_locked(offset - 0x100, v);
            else d_.violation("MMIO write to a read-only or unknown register");
        }
      }
      if (raise) d_.deliver();
    }
    uint64_t length() const override { return kMmioBytes; }

   private:
    FakeVgpuDevice& d_;
  };

  // The PCI structures: one class for the four windows, told apart by name.
  class PciWindow final : public hardware::driver::IRegisterSpace {
   public:
    PciWindow(FakeVgpuDevice& d, const char* name) : d_(d), name_(name) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      std::lock_guard<std::mutex> g(d_.mutex_);
      if (d_.dead) return ~uint64_t{0} >> (64 - 8 * bytes);
      uint64_t v = 0;
      const std::string n = name_;
      if (n == "common") v = d_.common_read_locked(offset, bytes);
      else if (n == "isr") {
        v = d_.isr_bits_;
        d_.isr_bits_ = 0;   // the read clears it
      } else if (n == "device") v = d_.config_read_locked(offset);
      else d_.violation("read of the notification area");
      d_.log_access(name_, offset, bytes, v, false);
      return v;
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      bool raise = false;
      {
        std::lock_guard<std::mutex> g(d_.mutex_);
        if (d_.dead) return;
        d_.log_access(name_, offset, bytes, value, true);
        const std::string n = name_;
        if (n == "common") d_.common_write_locked(offset, bytes, value);
        else if (n == "notify") {
          if (bytes != 2) d_.violation("notification not 16 bits");
          const uint32_t q = static_cast<uint32_t>(value);
          if (q >= 2 || offset != uint64_t{q} * d_.notify_multiplier) d_.violation("notification at the wrong address");
          raise = d_.notify_locked(q);
        } else if (n == "device") d_.config_write_locked(offset, static_cast<uint32_t>(value));
        else d_.violation("write to the ISR");
      }
      if (raise) d_.deliver();
    }
    uint64_t length() const override {
      const std::string n = name_;
      return n == "common" ? d_.pci_common_length : 0x1000;
    }

   private:
    FakeVgpuDevice& d_;
    const char* name_;
  };
  uint64_t common_read_locked(uint64_t offset, uint8_t bytes) {
    Queue* q = queue_sel_ < 2 ? &queues_[queue_sel_] : nullptr;
    auto width = [&](uint8_t w) { if (bytes != w) violation("common configuration access of the wrong width"); };
    switch (offset) {
      case 0x00: width(4); return features_sel_;
      case 0x04: width(4); return features_sel_ == 0 ? static_cast<uint32_t>(offered) : features_sel_ == 1 ? static_cast<uint32_t>(offered >> 32) : 0;
      case 0x08: width(4); return driver_sel_;
      case 0x0C: width(4); return driver_sel_ == 0 ? static_cast<uint32_t>(driver_features_) : static_cast<uint32_t>(driver_features_ >> 32);
      case 0x10: width(2); return config_vector_;
      case 0x12: width(2); return 2;
      case 0x14: width(1); return read_status_locked();
      case 0x15: width(1); return generation_ & 0xFF;
      case 0x16: width(2); return queue_sel_;
      case 0x18: width(2); return q ? (q->ready || q->size ? q->size : queue_max[queue_sel_]) : 0;
      case 0x1A: width(2); return q ? q->vector : 0xFFFF;
      case 0x1C: width(2); return q ? q->ready : 0;
      case 0x1E: width(2); return queue_sel_;
    }
    violation("common configuration read of an unknown field");
    return 0;
  }
  void common_write_locked(uint64_t offset, uint8_t bytes, uint64_t value) {
    Queue* q = queue_sel_ < 2 ? &queues_[queue_sel_] : nullptr;
    const uint32_t v = static_cast<uint32_t>(value);
    auto width = [&](uint8_t w) { if (bytes != w) violation("common configuration access of the wrong width"); };
    auto live = [&]() { if (!q) { violation("queue field with no queue selected"); return true; } if (q->ready) { violation("queue field written while live"); return true; } return false; };
    switch (offset) {
      case 0x00: width(4); features_sel_ = v; return;
      case 0x08: width(4); driver_sel_ = v; return;
      case 0x0C:
        width(4);
        if (driver_sel_ == 0) driver_features_ = (driver_features_ & ~0xFFFFFFFFull) | v;
        else if (driver_sel_ == 1) driver_features_ = (driver_features_ & 0xFFFFFFFFull) | (uint64_t{v} << 32);
        return;
      case 0x10: width(2); config_vector_ = accept_vector_locked(v); return;
      case 0x14: width(1); write_status_locked(static_cast<uint8_t>(v)); return;
      case 0x16: width(2); queue_sel_ = v; return;
      case 0x18: width(2); if (!live()) { if (v == 0 || v > queue_max[queue_sel_]) violation("queue_size out of range"); q->size = static_cast<uint16_t>(v); } return;
      case 0x1A: width(2); if (!live()) q->vector = refuse_queue_vectors ? 0xFFFF : accept_vector_locked(v); return;
      case 0x1C:
        width(2);
        if (q && v == 1) {
          if (q->size == 0 || (q->desc & 15) || (q->avail & 1) || (q->used & 3)) violation("queue enabled with bad size or alignment");
          q->ready = true;
        } else violation("queue_enable written with 0");
        return;
      case 0x20: width(4); if (!live()) q->desc = (q->desc & ~0xFFFFFFFFull) | v; return;
      case 0x24: width(4); if (!live()) q->desc = (q->desc & 0xFFFFFFFFull) | (uint64_t{v} << 32); return;
      case 0x28: width(4); if (!live()) q->avail = (q->avail & ~0xFFFFFFFFull) | v; return;
      case 0x2C: width(4); if (!live()) q->avail = (q->avail & 0xFFFFFFFFull) | (uint64_t{v} << 32); return;
      case 0x30: width(4); if (!live()) q->used = (q->used & ~0xFFFFFFFFull) | v; return;
      case 0x34: width(4); if (!live()) q->used = (q->used & 0xFFFFFFFFull) | (uint64_t{v} << 32); return;
    }
    violation("common configuration write of an unknown or read-only field");
  }

  // The PCI function: configuration space with the capabilities, BARs that answer the sizing probe.
  class Pci final : public hardware::IPciBus {
   public:
    explicit Pci(FakeVgpuDevice& d) : d_(d) {}
    const char* name() const override { return "fake-vgpu-pci"; }
    bool initialize() override { return true; }
    void shutdown() override {}
    uint32_t device_count() const override { return 1; }
    bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
      if (index != 0) return false;
      *out = d_.pci_info();
      return true;
    }
    uint32_t read32(hardware::PciAddress, uint16_t offset) const override {
      std::lock_guard<std::mutex> g(d_.mutex_);
      build();
      if (offset == 0x10 + 4 * 4) return bar_probe_[4] ? static_cast<uint32_t>(~(kBar4Bytes - 1)) | 0x4 : static_cast<uint32_t>(kBar4) | 0x4;
      if (offset == 0x10 + 4 * 5) return bar_probe_[5] ? 0xFFFFFFFFu : static_cast<uint32_t>(kBar4 >> 32);
      if (offset == 0x10 + 4 * 2) return bar_probe_[2] ? static_cast<uint32_t>(~(kBar2Bytes - 1)) | 0xC : static_cast<uint32_t>(kBar2) | 0xC;
      if (offset == 0x10 + 4 * 3) return bar_probe_[3] ? static_cast<uint32_t>(~(kBar2Bytes - 1) >> 32) : static_cast<uint32_t>(kBar2 >> 32);
      if (offset + 4u > sizeof(config_)) return 0xFFFFFFFFu;
      uint32_t v;
      memcpy(&v, &config_[offset], 4);
      if (offset == kMsixCap) v = (v & 0xFFFFu) | ((uint32_t{d_.msix_control_} | ((d_.msix_entries - 1u) & 0x7FFu)) << 16);
      return v;
    }
    void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
      std::lock_guard<std::mutex> g(d_.mutex_);
      build();
      for (uint32_t bar : {2u, 3u, 4u, 5u}) {
        if (offset != 0x10 + 4 * bar) continue;
        if (value == 0xFFFFFFFFu && (command_ & 2)) d_.violation("BAR sized with memory decoding on");
        bar_probe_[bar] = value == 0xFFFFFFFFu;
        return;
      }
      if (offset == 0x04) {
        command_ = value & 0xFFFF;
        memcpy(&config_[4], &command_, 2);
        return;
      }
      if (offset == kMsixCap && d_.msix_entries != 0) {   // message control: enable (bit 15) and function mask (bit 14) are writable
        d_.msix_control_ = static_cast<uint16_t>((value >> 16) & 0xC000);
        if (!d_.msix_on_locked()) {   // MSI-X off: the device can no longer use its vectors
          d_.config_vector_ = 0xFFFF;
          for (Queue& q : d_.queues_) q.vector = 0xFFFF;
        }
        return;
      }
      d_.violation("unexpected configuration write");
    }
    uint64_t memory_bar(hardware::PciAddress, uint8_t index) const override { return index == 4 ? kBar4 : index == 2 ? kBar2 : index == 1 ? kBar1 : 0; }
    static constexpr uint16_t kMsixCap = 0x40;
    uint16_t find_capability(hardware::PciAddress, uint8_t id) const override {
      std::lock_guard<std::mutex> g(d_.mutex_);
      build();
      for (uint16_t at = config_[0x34]; at; at = config_[at + 1])
        if (config_[at] == id) return at;
      return 0;
    }

   private:
    void build() const {   // (mutex held) the capabilities as the knobs say
      if (built_) return;
      built_ = true;
      memset(config_, 0, sizeof config_);
      const uint32_t ids = 0x10501AF4;
      memcpy(&config_[0], &ids, 4);
      command_ = 0x0006;
      memcpy(&config_[4], &command_, 2);
      config_[6] = d_.pci_capabilities ? 0x10 : 0;   // status: capability list
      config_[0x0B] = 0x03;
      config_[0x34] = d_.pci_capabilities ? 0x40 : 0;
      uint8_t at = 0x40;
      auto cap = [&](uint8_t type, uint8_t bar, uint32_t offset, uint32_t length, uint8_t len, uint8_t id = 0) {
        config_[at] = 0x09;
        config_[at + 1] = 0;
        config_[at + 2] = len;
        config_[at + 3] = type;
        config_[at + 4] = bar;
        config_[at + 5] = id;
        memcpy(&config_[at + 8], &offset, 4);
        memcpy(&config_[at + 12], &length, 4);
        const uint8_t here = at;
        at = static_cast<uint8_t>(at + ((len + 3) & ~3));
        config_[here + 1] = at;
        return here;
      };
      // MSI-X first (a non-vendor capability the walk must skip): table at BAR 1 offset 0, pending bits at BAR 1 + 0x800. With no table
      // entries the capability is a vendor-neutral placeholder id 0x05 (MSI, never used by the unit) so that the layout stays the same.
      config_[at] = d_.msix_entries != 0 ? 0x11 : 0x05;
      config_[at + 1] = static_cast<uint8_t>(at + 12);
      const uint32_t table = 1, pba = 0x800 | 1;
      memcpy(&config_[at + 4], &table, 4);
      memcpy(&config_[at + 8], &pba, 4);
      at = static_cast<uint8_t>(at + 12);
      cap(1, 4, 0x0000, static_cast<uint32_t>(d_.pci_common_length), 16);
      cap(3, 4, 0x1000, 0x1000, 16);
      cap(4, 4, 0x2000, 0x1000, 16);
      if (!d_.pci_omit_notify) {
        const uint8_t n = cap(2, 4, 0x3000, 0x1000, 20);
        memcpy(&config_[n + 16], &d_.notify_multiplier, 4);
      }
      uint8_t last = 0;
      if (d_.pci_shm) {
        last = cap(8, 2, static_cast<uint32_t>(d_.pci_shm_offset), static_cast<uint32_t>(d_.pci_shm_length), 24, 1);
        const uint32_t hi_offset = static_cast<uint32_t>(d_.pci_shm_offset >> 32), hi_length = static_cast<uint32_t>(d_.pci_shm_length >> 32);
        memcpy(&config_[last + 16], &hi_offset, 4);
        memcpy(&config_[last + 20], &hi_length, 4);
      }
      // End of the list: the last capability points nowhere.
      for (uint16_t c = 0x40; c < 0x100;) {
        const uint8_t next = config_[c + 1];
        if (next == 0 || next >= at || config_[next] == 0) {
          config_[c + 1] = 0;
          break;
        }
        c = next;
      }
      (void)last;
    }
    FakeVgpuDevice& d_;
    mutable uint8_t config_[256] = {};
    mutable bool built_ = false;
    mutable uint32_t command_ = 0;
    mutable bool bar_probe_[6] = {};
  };

  class Mapper final : public hardware::IRegisterMapper {
   public:
    explicit Mapper(FakeVgpuDevice& d) : d_(d) {}
    bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
      if (window(physical, length, region, MapKind::Registers)) return true;
      if (physical < kBar1 || length > sizeof(d_.msix_table_) || physical - kBar1 > sizeof(d_.msix_table_) - length) {
        d_.violation("mapping outside the MSI-X table");
        return false;
      }
      *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(d_.msix_table_) + (physical - kBar1), length);
      return true;
    }
    bool map_cached(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
      return !d_.refuse_cached_map && window(physical, length, region, MapKind::Cached);
    }
    bool map_uncached(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
      return window(physical, length, region, MapKind::Uncached);
    }

   private:
    // The host-visible window (shared memory region 1): the test's memory, identity-mapped.
    bool window(uint64_t physical, uint64_t length, hardware::MmioRegion* region, MapKind kind) {
      if (d_.shm_length == 0 || physical < d_.shm_base || length > d_.shm_length || physical - d_.shm_base > d_.shm_length - length) return false;
      *region = hardware::MmioRegion(physical, length);
      d_.last_window_map = kind;
      return true;
    }

   public:

   private:
    FakeVgpuDevice& d_;
  };

  class Spaces final : public hardware::driver::IRegisterSpaceSource {
   public:
    explicit Spaces(FakeVgpuDevice& d) : d_(d) {}
    hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      hardware::driver::IRegisterSpace* space = nullptr;
      if (physical == kMmioBase) space = &d_.mmio_;
      else if (physical == kBar4 + 0x0000) space = &d_.common_;
      else if (physical == kBar4 + 0x1000) space = &d_.isr_;
      else if (physical == kBar4 + 0x2000) space = &d_.device_cfg_;
      else if (physical == kBar4 + 0x3000) space = &d_.notify_;
      if (space && bytes > space->length()) return nullptr;
      return space;
    }

   private:
    FakeVgpuDevice& d_;
  };

  DmaArena& memory_;
  EventLog* log_;
  mutable std::mutex mutex_;
  uint8_t status_ = 0;
  uint32_t reset_left_ = 0;
  uint64_t driver_features_ = 0;
  uint32_t features_sel_ = 0, driver_sel_ = 0, queue_sel_ = 0, shm_sel_ = 0;
  uint16_t config_vector_ = 0xFFFF;
  uint16_t msix_control_ = 0;
  alignas(16) uint8_t msix_table_[16 * 64] = {};
  std::vector<uint32_t> pending_messages_;
  bool pending_intx_ = false;
  uint32_t masked_messages_ = 0, messages_sent_ = 0;
  Queue queues_[2];
  std::vector<uint16_t> held_[2];
  uint32_t isr_bits_ = 0;
  uint32_t events_ = 0, events_cleared_ = 0;
  uint32_t generation_ = 0;
  uint32_t resets_ = 0;
  std::map<uint32_t, Resource> resources_;
  std::map<uint32_t, Context> contexts_;
  std::vector<Submit> submits_;
  std::vector<uint8_t> last_uuid_;
  std::vector<Flush> flushes_;
  std::vector<Command> commands_;
  std::vector<Access> accesses_;
  std::vector<std::string> violations_;
  CursorState cursor_;
  uint32_t unrefs_while_shown_ = 0;
  std::vector<std::vector<uint8_t>> raw_;
  MmioWindow mmio_;
  PciWindow common_, notify_, isr_, device_cfg_;
  Pci pci_;
  Mapper mapper_{*this};
  Spaces spaces_;
};

}  // namespace drivertest
