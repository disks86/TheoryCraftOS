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

// Channels and engines through RM (docs/Hardware/Nvidia/GspRm.md sections 10.6, 10.7, 11, 13):
//
//   - the device-info table (paged), translated to NV2080 engine types, grouped into runlists, with the SW engine, unknown engines and on
//     GB20x the graphics copy engines without a GR engine skipped;
//   - channel allocation (NV_CHANNEL_ALLOC_PARAMS of both versions with the NVOS04 flags, memory descriptors and internal flags), bind,
//     schedule, the doorbell token, and freeing;
//   - the falcon context sizes (0x20800a42 / 0x208001b0), the single-buffer PROMOTE_CTX of the falcon engines, engine objects;
//   - the GR context buffers: sizes, page sizes, alignments, the entry-list PROMOTE_CTX with global buffers shared after the first channel,
//     the golden-context channel and the TU10x 570.144 scrubber channel (bug 4208224);
//   - the GR information of 11.2.
//
// VRAM, the host's page tables and VA mappings belong to the family unit; it lends them through INvGspGpuMemory.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspVm.hpp"

namespace hardware::nv_gsp {

// What the family unit provides: VRAM, mappings in a channel's VA space, and the host side of an RM-shared VA space.
class INvGspGpuMemory {
 public:
  // Zeroed VRAM of `bytes` for `page_size` pages; false when VRAM runs out.
  virtual bool allocate_vram(uint64_t bytes, uint64_t page_size, uint64_t* address) = 0;
  virtual void free_vram(uint64_t address, uint64_t bytes) = 0;
  // A privileged mapping of `bytes` at `address` in the VA space whose RM handle is `vaspace`, VA aligned to `alignment`.
  virtual bool map(uint32_t vaspace, uint64_t address, uint64_t bytes, uint64_t page_size, uint64_t alignment, bool read_only, uint64_t* va) = 0;
  virtual void unmap(uint32_t vaspace, uint64_t va, uint64_t bytes) = 0;
  // For a new RM-shared VA space: reserve RM's window (kRmManagedVaStart, kRmManagedVaSize) at page shift 29 in the host's tables and report
  // the levels over it, from the top (at most kMaxPdeLevels). Then release_vaspace() when the VA space goes.
  virtual bool reserve_rm_window(uint32_t vaspace, NvGspPdeLevel* levels, uint32_t* count) = 0;
  virtual void release_vaspace(uint32_t vaspace) = 0;

 protected:
  ~INvGspGpuMemory() = default;
};

// --- 10.6 device info and runlists

inline constexpr uint32_t kMaxDeviceEngines = 64;
inline constexpr uint32_t kMaxRunlists = 32;
inline constexpr uint32_t kMaxChannels = 2048;
inline constexpr uint32_t kMaxDeviceInfoPages = 16;   // 32 entries each

struct NvGspEngine {
  uint32_t engine_desc = 0;       // engineData[0]: the key for the falcon context size
  uint32_t rm_type = 0;           // engineData[2]
  uint32_t nv2080_type = 0;       // translated
  NvGspEngineId id;
  uint32_t runlist = 0;           // engineData[3]
  uint32_t mmu_fault_id = 0;      // [4]
  uint32_t instance = 0;          // [10]
  uint32_t runlist_engine_id = 0; // [13]
  uint32_t context_size = 0;      // 10.7: the falcon context size; 0 = none known (the engine cannot be used for objects that need one)
  char name[17] = {};
};

struct NvGspRunlist {
  uint32_t id = 0;
  uint32_t pri_base = 0;          // engineData[11]
  uint32_t chram_pri_base = 0;    // engineData[14]
  uint64_t engines = 0;           // bit i: NvGspDeviceInfo::engines[i] runs on this runlist
  bool has_gr = false;
};

struct NvGspDeviceInfo {
  uint32_t engine_count = 0;
  NvGspEngine engines[kMaxDeviceEngines];
  uint32_t runlist_count = 0;
  NvGspRunlist runlists[kMaxRunlists];
  uint32_t skipped_sw = 0, skipped_unknown = 0, skipped_grce = 0;

  [[nodiscard]] const NvGspEngine* find(uint32_t nv2080_type) const;
  [[nodiscard]] const NvGspRunlist* runlist(uint32_t id) const;
};

enum class NvGspDeviceInfoStatus : uint8_t { Ok, Rpc, BadReply, TooMany };
struct NvGspDeviceInfoResult {
  NvGspDeviceInfoStatus status = NvGspDeviceInfoStatus::Ok;
  NvGspRmResult rm;
  bool ok() const { return status == NvGspDeviceInfoStatus::Ok; }
};

// Decodes one page of NV2080_CTRL_FIFO_GET_DEVICE_INFO_TABLE_PARAMS into `out` (engines appended, untranslated runlists not yet built).
// Returns false for a page whose count is out of range.
[[nodiscard]] bool nv_gsp_parse_device_info_page(NvGspVersion version, ConstByteView page, NvGspDeviceInfo* out, uint32_t* entries, bool* more);
// The whole query on (`client`, `subdevice`), pages until bMore is clear; then the runlists. `grce_mask` is NV_CE_GRCE_MASK bits 9:0 on GB20x
// (0 elsewhere): a graphics copy engine whose runlist has no GR engine is dropped.
[[nodiscard]] NvGspDeviceInfoResult nv_gsp_get_device_info(NvGspRpc& rpc, uint32_t client, uint32_t subdevice, uint32_t grce_mask, NvGspDeviceInfo* out);
// NV_CE_GRCE_MASK of the chip: read on GB20x (BAR0 0x1040d8 bits 9:0), 0 on every other family.
[[nodiscard]] uint32_t nv_gsp_grce_mask(const NvGspChip& chip, driver::IRegisterSpace& bar0);
// The first channel ID the host may use: 0 with 535.113.01, 1 with 570.144 (RM reserves chid 0).
[[nodiscard]] uint32_t nv_gsp_first_chid(NvGspVersion version);

// --- 10.6 channels

struct NvGspChannelConfig {
  uint32_t chid = 0;
  uint32_t runlist = 0;            // for the doorbell token
  uint32_t runqueue = 0;           // 0 or 1
  bool privileged = false;         // a kernel channel: PRIVILEGED_CHANNEL and privilege ADMIN
  uint64_t gpfifo_va = 0;
  uint64_t gpfifo_bytes = 0;       // a multiple of 8
  uint32_t vaspace = 0;            // the VA-space object
  uint32_t engine_type = 0;        // NV2080_ENGINE_TYPE of the runlist's engine
  uint64_t inst_address = 0, inst_size = 0;
  uint64_t userd_address = 0, userd_size = 0;
  uint64_t mthdbuf_address = 0, mthdbuf_size = 0;
  uint32_t handle = 0;             // 0: kChannelHandleBase | chid
};
inline constexpr uint64_t kRamfcBytes = 0x200;
// Whether `config` can be encoded for the version (chid in range and not reserved, GPFIFO size, runqueue, the memory descriptors).
[[nodiscard]] bool nv_gsp_channel_config_valid(NvGspVersion version, const NvGspChannelConfig& config);
// NV_CHANNEL_ALLOC_PARAMS of the version. False for an invalid configuration or when host memory runs out.
[[nodiscard]] bool nv_gsp_channel_params(NvGspVersion version, const NvGspChannelConfig& config, ByteBuffer* out);
// The doorbell token: (runlist << 16) | chid, with bit 30 on GB20x.
[[nodiscard]] uint32_t nv_gsp_doorbell_token(NvGspFamily family, uint32_t runlist, uint32_t chid);
// NV2080_CTRL_CMD_CE_GET_FAULT_METHOD_BUFFER_SIZE on the client's subdevice.
[[nodiscard]] NvGspRmResult nv_gsp_method_buffer_size(NvGspRmClient& client, uint32_t* bytes);

enum class NvGspChannelStep : uint8_t { None, Params, Alloc, Bind, Schedule };
struct NvGspChannelResult {
  NvGspRmResult rm;
  NvGspChannelStep failed = NvGspChannelStep::None;
  uint32_t handle = 0;
  uint32_t doorbell_token = 0;
  bool ok() const { return failed == NvGspChannelStep::None; }
};
// 10.6 steps 3 to 5: the channel object under the device (class per family), bind to its engine, enable scheduling. A failure after the
// allocation frees the channel again.
[[nodiscard]] NvGspChannelResult nv_gsp_alloc_channel(NvGspRmClient& client, NvGspFamily family, const NvGspChannelConfig& config);

// --- 10.7, 13 falcon engines and engine objects

// The constructed-falcon query (0x20800a42 on 535.113.01, 0x208001b0 on 570.144) on the internal subdevice; each entry's ctxBufferSize is
// kept on the engines whose descriptor matches. Returns BadReply in `status` for a count above 64.
[[nodiscard]] NvGspRmResult nv_gsp_get_falcon_context_sizes(NvGspRpc& rpc, NvGspInternal internal, NvGspDeviceInfo* info);
// PROMOTE_CTX, single-buffer form, for a falcon engine's context buffer of a channel (10.7 step 3).
[[nodiscard]] NvGspRmResult nv_gsp_promote_engine_context(NvGspRmClient& client, uint32_t channel, uint32_t chid, uint32_t nv2080_type, uint64_t va,
                                                          uint64_t bytes);
// An engine object on a channel (13): the family's class for the engine and its allocation parameters.
[[nodiscard]] NvGspRmResult nv_gsp_alloc_engine_object(NvGspRmClient& client, NvGspFamily family, uint32_t channel, uint32_t handle, uint32_t nv2080_type);

// --- 11.1 GR context buffers

enum class NvGspGrBuffer : uint8_t { Main, Patch, BundleCb, Pagepool, AttributeCb, RtvCbGlobal, FecsEvent, PrivAccessMap, UnrestrictedPrivAccessMap, Count };
inline constexpr uint32_t kGrBufferCount = static_cast<uint32_t>(NvGspGrBuffer::Count);

struct NvGspGrBufferPlan {
  uint16_t promote_id = 0;
  uint64_t size = 0;            // 0: RM reported none, the buffer is left out
  uint64_t page_size = 0;
  uint64_t alignment = 0;
  bool global = false, initialise = false, read_only = false;
};
struct NvGspGrContextPlan {
  NvGspGrBufferPlan buffers[kGrBufferCount];
};
// The plan from a STATIC_KGR_GET_CONTEXT_BUFFERS_INFO reply of the version (element 0). False when the reply is short.
[[nodiscard]] bool nv_gsp_parse_gr_context_plan(NvGspVersion version, ConstByteView reply, NvGspGrContextPlan* out);
[[nodiscard]] NvGspRmResult nv_gsp_get_gr_context_plan(NvGspRpc& rpc, NvGspInternal internal, NvGspGrContextPlan* out);
// The page size for a buffer of `bytes` (2 MiB, 64 KiB or 4 KiB).
[[nodiscard]] uint64_t nv_gsp_gr_page_size(uint64_t bytes);

// One channel's GR buffers: what it owns (freed after the channel) and what it maps.
struct NvGspGrChannelBuffers {
  struct Entry {
    uint64_t address = 0, bytes = 0, va = 0;
    bool owned = false, mapped = false;
  };
  Entry entries[kGrBufferCount];
  uint32_t vaspace = 0;
};

class NvGspGrContext {
 public:
  explicit NvGspGrContext(const NvGspGrContextPlan& plan) : plan_(plan) {}
  NvGspGrContext(const NvGspGrContext&) = delete;
  NvGspGrContext& operator=(const NvGspGrContext&) = delete;

  const NvGspGrContextPlan& plan() const { return plan_; }
  bool has_globals() const { return globals_ready_; }
  // 11.1 step 3: allocates and maps this channel's buffers and promotes them (GR0) on `client`'s subdevice. The first call allocates every
  // buffer and keeps the global ones; later calls allocate MAIN and PATCH only and leave UNRESTRICTED_PRIV_ACCESS_MAP out. On a failure
  // nothing of this call stays allocated or mapped.
  [[nodiscard]] NvGspRmResult promote(NvGspRmClient& client, INvGspGpuMemory& memory, uint32_t channel, uint32_t chid, uint32_t vaspace,
                                      NvGspGrChannelBuffers* out);
  // After the channel object was freed (RM uses the buffers while it tears the channel down): unmaps and frees what the channel owned.
  void release_channel(INvGspGpuMemory& memory, NvGspGrChannelBuffers* buffers);
  // Frees the global buffers (driver unload).
  void release_globals(INvGspGpuMemory& memory);

 private:
  NvGspGrContextPlan plan_;
  uint64_t global_address_[kGrBufferCount] = {};
  bool global_allocated_[kGrBufferCount] = {};
  bool globals_ready_ = false;
};

// The golden-context channel of 11.1: instance memory, an RM-shared VA space (kVaSpaceHandle), a privileged GR channel (0xf1f00000) with the
// first usable chid, every buffer promoted, the 3D object (0x97000000) allocated and everything but the global buffers freed again.
struct NvGspGoldenConfig {
  uint32_t method_buffer_bytes = 0;   // nv_gsp_method_buffer_size()
};
inline constexpr uint64_t kGoldenInstanceBytes = 0x12000;
inline constexpr uint64_t kUserdBytes = 0x200;
[[nodiscard]] NvGspRmResult nv_gsp_golden_context(NvGspRmClient& client, NvGspFamily family, NvGspGrContext& gr, INvGspGpuMemory& memory,
                                                  const NvGspGoldenConfig& config);

// The TU10x 570.144 scrubber channel (11.1, bug 4208224).
[[nodiscard]] bool nv_gsp_needs_scrubber_channel(const NvGspChip& chip, NvGspVersion version);
class NvGspScrubberChannel {
 public:
  static constexpr uint32_t kVaSpace = 0xdada0042, kChannel = 0xdada0045, kObject = 0xdada0046;
  // At every GR init: instance memory (0x2000 + method buffer), the RM-shared VA space, the GR0 channel on `chid` (kept by the caller
  // across suspend), its buffers promoted, the 3D object, then KGR_INIT_BUG4208224_WAR with bTeardown 0.
  [[nodiscard]] NvGspRmResult init(NvGspRmClient& client, NvGspFamily family, NvGspGrContext& gr, INvGspGpuMemory& memory, uint32_t chid,
                                   uint32_t method_buffer_bytes);
  // At GR fini: the control with bTeardown 1, then the 3D object, the channel, the buffers, the VA space, the instance memory.
  [[nodiscard]] NvGspRmResult fini(NvGspRmClient& client, NvGspGrContext& gr, INvGspGpuMemory& memory);
  bool active() const { return active_; }

 private:
  NvGspGrChannelBuffers buffers_;
  uint64_t inst_address_ = 0, inst_bytes_ = 0;
  bool active_ = false;
};

// --- 11.2

// The user-space "units" value: (TPCs << 8) | GPCs, from the static information's GPC and TPC masks.
[[nodiscard]] uint32_t nv_gsp_gr_units(const NvGspStaticInfo& info);
struct NvGspZcullInfo {
  uint32_t width_align = 0, height_align = 0, pixel_squares_by_aliquots = 0, aliquot_total = 0, region_byte_multiplier = 0,
           region_header_size = 0, subregion_header_size = 0, subregion_count = 0, subregion_width_align = 0, subregion_height_align = 0;
};
// NV2080_CTRL_CMD_GR_GET_ZCULL_INFO on the client's subdevice (11.2 gives it for 570.144 only; NotInVersion on 535.113.01).
[[nodiscard]] NvGspRmResult nv_gsp_get_zcull_info(NvGspRmClient& client, NvGspZcullInfo* out);

}  // namespace hardware::nv_gsp
