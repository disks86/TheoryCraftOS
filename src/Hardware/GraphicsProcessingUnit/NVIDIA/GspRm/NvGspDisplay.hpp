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

// The display engine through GSP-RM (docs/Hardware/Nvidia/GspRm.md section 12):
//
//   - 12.2 bring-up: display instance memory told to RM, NV04_DISPLAY_COMMON, the static info, the backlight table, manual DP, heads,
//     SORs, every supported display with its OR, connector and DP capabilities, the hotplug and DP IRQ event objects, the root object;
//     and the display interrupt vectors from the RM interrupt table;
//   - 12.3 channels: the push-buffer control of both versions, channel allocation (DMA and PIO forms), the user areas, and the PUT
//     saved before a channel is freed and given back when it is allocated again (resume);
//   - 12.3 step 4 the display RAMHT: NVIDIA's hash, linear probing, the context word, and the object slots of instance memory.
//
// The method streams themselves (DisplayEvo.md) and the VRAM mapping through which the RAMHT is written belong to the family unit.
//
// Threads: NvGspDisplay is driven by one thread at a time (the family unit's display thread, which also handles the hotplug events); it
// holds no lock of its own. NvGspRmClient underneath may be shared with other threads.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFifo.hpp"

namespace hardware::nv_gsp {

// --- 12.2

inline constexpr uint64_t kDisplayInstanceBytes = 0x10000;   // 64 KiB of VRAM
inline constexpr uint32_t kDisplaySorMask = 0xf;              // step 7: four SORs
inline constexpr uint32_t kMaxDisplayIds = 32;                 // display IDs are one-hot bits of a u32 mask
inline constexpr uint32_t kMaxDisplayHeads = 8;
inline constexpr uint32_t kMaxDisplayWindows = 32;
inline constexpr uint32_t kMaxConnectorEntries = 4;            // NV0073_CTRL_MAX_CONNECTORS
inline constexpr uint32_t kRmStatusNotSupported = 0x56;        // NV_ERR_NOT_SUPPORTED

// NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO of either version (fields absent from a version stay 0).
struct NvGspDisplayStaticInfo {
  uint32_t fe_hw_sys_cap = 0;
  uint32_t window_present_mask = 0;
  uint32_t num_heads = 0;
  uint32_t i2c_port = 0;
  uint32_t internal_disp_active_mask = 0;
  uint32_t embedded_dp_mask = 0;      // 570.144
  uint32_t num_disp_channels = 0;     // 570.144
  bool fb_remapper = false;
  bool primary_vga = false;           // 535.113.01
  bool external_mux = false, internal_mux = false;   // 570.144
};
[[nodiscard]] bool nv_gsp_parse_display_static_info(NvGspVersion version, ConstByteView reply, NvGspDisplayStaticInfo* out);

struct NvGspOrInfo {
  uint32_t index = 0, type = 0, protocol = 0, location = 0, dither_type = 0, dither_algo = 0, root_port = 0, dcb_index = 0;
  uint64_t vbios_address = 0;
  bool lit_by_vbios = false, dynamic = false;
  bool is_dp() const;   // a SOR driving DP_A or DP_B
};
// One connector-data entry: the 12-byte record read as three words (see the status file: the document names the fields' meaning, not
// their layout).
struct NvGspConnectorEntry {
  uint32_t index = 0, type = 0, location = 0;
};
struct NvGspConnectorData {
  uint32_t flags = 0, ddc_partners = 0, count = 0, platform = 0;
  NvGspConnectorEntry entries[kMaxConnectorEntries];
};
struct NvGspDscCaps {
  bool supported = false;
  uint32_t encoder_color_formats = 0, line_buffer_kb = 0, rate_buffer_kb = 0, bpp_precision = 0, max_slices = 0, line_buffer_bit_depth = 0;
};
struct NvGspDpCaps {
  uint32_t max_link_rate = 0;       // the reply's MAX_LINK_RATE value (1 = 1.62 ... 4 = 8.10 Gbps)
  uint32_t max_link_bw = 0;         // the same in the DPCD encoding (0x06, 0x0a, 0x14, 0x1e); 0 when none
  uint32_t dp_versions = 0, uhbr = 0, min_pclk_compressed = 0;
  bool multistream = false, single_head_mst = false, fec = false, train_phy_repeater = false, override_link_bw = false;
  bool sc_enabled = false, increased_watermark_limits = false, pc2_disabled = false, rg_flush = false, downspread = false;
  NvGspDscCaps dsc;
};
// The DPCD link-bandwidth code of a MAX_LINK_RATE value (0 for NONE or an unknown value).
[[nodiscard]] uint32_t nv_gsp_dp_link_bw_of_rate(uint32_t max_link_rate);
[[nodiscard]] bool nv_gsp_parse_dp_caps(NvGspVersion version, ConstByteView reply, NvGspDpCaps* out);

struct NvGspDisplayOutput {
  uint32_t display_id = 0;          // one bit
  NvGspOrInfo or_info;
  NvGspConnectorData connector;
  bool has_dp_caps = false;
  NvGspDpCaps dp;
};

// The display vectors of the RM interrupt table (12.2 step 11): MC_ENGINE_IDX_DISP, and on GB20x the low-latency vector (DISP instance 1,
// MC_ENGINE_IDX_DISP_LOW of 570.144). False when the table has no DISP entry.
struct NvGspDisplayVectors {
  uint32_t stall = 0;
  uint32_t low_latency = 0;
  bool low_latency_valid = false;
};
[[nodiscard]] bool nv_gsp_find_display_vectors(NvGspVersion version, NvGspFamily family, const NvGspIntrTable& table, NvGspDisplayVectors* out);

// --- 12.3

enum class NvGspDisplayChannelKind : uint8_t { Core, Window, WindowImmediate, Cursor };
enum class NvGspPushBufferAperture : uint8_t { Vidmem, SysmemNoncoherent, SysmemCoherent };
struct NvGspPushBuffer {
  NvGspPushBufferAperture aperture = NvGspPushBufferAperture::Vidmem;
  uint64_t address = 0;
  uint64_t bytes = 0;               // a multiple of 4; ignored for the cursor
};

// The display channel number: 0 core, 1 + w window, 33 + w window-immediate, 73 + h cursor. False for an instance out of range.
[[nodiscard]] bool nv_gsp_display_channel_number(NvGspDisplayChannelKind kind, uint32_t instance, uint32_t* number);
// The BAR0 offset of a channel's user area (PUT is its first word).
[[nodiscard]] bool nv_gsp_display_user_area(NvGspDisplayChannelKind kind, uint32_t instance, uint64_t* offset);
// The class of a channel kind on a family (0 without a display engine).
[[nodiscard]] uint32_t nv_gsp_display_channel_class(NvGspFamily family, NvGspDisplayChannelKind kind);
// NV2080_CTRL_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER_PARAMS of a version. False for a push buffer without bytes (non-cursor) or misaligned.
[[nodiscard]] bool nv_gsp_display_pushbuffer_params(NvGspVersion version, NvGspDisplayChannelKind kind, uint32_t class_id, uint32_t instance,
                                                    const NvGspPushBuffer& pb, ByteBuffer* out);
// The channel allocation parameters: NV50VAIO_CHANNELDMA (core, windows; `put` = the initial PUT) or NV50VAIO_CHANNELPIO (cursor).
[[nodiscard]] bool nv_gsp_display_channel_params(NvGspVersion version, NvGspDisplayChannelKind kind, uint32_t instance, uint32_t put, ByteBuffer* out);

// --- 12.3 step 4: the display RAMHT, in the first 0x2000 bytes of display instance memory (1024 entries of {handle, context}); objects
// (32 bytes each) follow from 0x2000. Works on a view of that memory (the family unit's mapping, or a shadow it copies out).

inline constexpr uint32_t kRamhtBytes = 0x2000;
inline constexpr uint32_t kRamhtEntries = 1024;
inline constexpr uint32_t kDisplayObjectBytes = 32;
inline constexpr uint32_t kDisplayObjectSlots = static_cast<uint32_t>((kDisplayInstanceBytes - kRamhtBytes) / kDisplayObjectBytes);

// NVIDIA's hash of (handle, client, channel number): the slot to try first.
[[nodiscard]] uint32_t nv_gsp_ramht_hash(uint32_t handle, uint32_t client, uint32_t channel);
// The context word: CHN 31:25, INSTANCE 24:14 (object byte offset / 32), CLIENT_ID 13:0 (client & 0x3fff). False for an offset outside the
// object area or not 32-byte aligned, or a channel number above 127.
[[nodiscard]] bool nv_gsp_ramht_context(uint32_t client, uint32_t channel, uint32_t object_offset, uint32_t* context);

class NvGspDisplayRamht {
 public:
  enum class Status : uint8_t { Ok, Full, Exists, NotFound, Invalid };
  // `instance` is the whole 64 KiB of display instance memory; the table part is cleared.
  explicit NvGspDisplayRamht(ByteView instance);
  bool valid() const { return valid_; }

  // An entry for `handle` of `client` bound on `channel`, pointing at the object at `object_offset`.
  [[nodiscard]] Status insert(uint32_t handle, uint32_t client, uint32_t channel, uint32_t object_offset);
  // Removes it and moves the rest of its probe run back so that every remaining entry is still found from its hash.
  [[nodiscard]] Status remove(uint32_t handle, uint32_t client, uint32_t channel);
  // The slot holding the entry, or NotFound.
  [[nodiscard]] Status find(uint32_t handle, uint32_t client, uint32_t channel, uint32_t* slot) const;
  uint32_t used() const { return used_; }

  // Object slots from 0x2000 up (32 bytes each, zeroed when taken): the byte offset in instance memory.
  [[nodiscard]] bool allocate_object(uint32_t* offset);
  [[nodiscard]] bool free_object(uint32_t offset);

 private:
  bool matches(uint32_t slot, uint32_t handle, uint32_t client, uint32_t channel) const;
  bool empty(uint32_t slot) const;
  void write(uint32_t slot, uint32_t handle, uint32_t context);

  ByteView instance_;
  bool valid_ = false;
  uint32_t used_ = 0;
  uint64_t object_bitmap_[(kDisplayObjectSlots + 63) / 64] = {};
};

// --- the display

enum class NvGspDisplayStep : uint8_t {
  None, AlreadyUp, Unsupported, InstanceMemory, WriteInstMem, Common, StaticInfo, Backlight, ManualDp, NumHeads, HeadMask, Supported, OrInfo, Connector,
  DpCaps, Events, Root,
};
[[nodiscard]] const char* nv_gsp_display_step_name(NvGspDisplayStep step);

struct NvGspDisplayResult {
  NvGspRmResult rm;
  NvGspDisplayStep failed = NvGspDisplayStep::None;
  uint32_t display_id = 0;    // the display being queried when a per-display step failed
  bool ok() const { return failed == NvGspDisplayStep::None; }
};

struct NvGspDisplayConfig {
  // The platform's ACPI backlight table (NBCI/NVHG _DSM subfunction 0x14); empty when the platform has none (step 4 is skipped).
  ConstByteView backlight_table;
  uint64_t hotplug_cookie = 0, dp_irq_cookie = 0;   // handed back with every routed event (14.3)
};

class NvGspDisplay {
 public:
  NvGspDisplay(NvGspRmClient& client, NvGspInternal internal, NvGspFamily family, INvGspGpuMemory& memory)
      : client_(client), internal_(internal), family_(family), memory_(memory) {}
  NvGspDisplay(const NvGspDisplay&) = delete;
  NvGspDisplay& operator=(const NvGspDisplay&) = delete;

  // 12.2 steps 1 to 10. On a failure everything done so far is undone (if RM refuses one of those frees, see tear_down()). `display_present`
  // is the 4.3 fuse: false (or a family without a display engine) gives Unsupported without touching RM. AlreadyUp while anything of an
  // earlier bring-up is still held.
  [[nodiscard]] NvGspDisplayResult bring_up(bool display_present, const NvGspDisplayConfig& config);
  // Frees the root object (and with it the channels), the event objects, the common object and then the instance memory. Continues past
  // failures and returns the first. An object RM refused to free stays held, and the instance memory with it while the root or common
  // object lives; calling tear_down() again retries them.
  [[nodiscard]] NvGspRmResult tear_down();
  bool up() const { return up_; }

  const NvGspDisplayStaticInfo& static_info() const { return static_info_; }
  uint64_t instance_address() const { return inst_address_; }
  uint32_t num_heads() const { return num_heads_; }
  uint32_t head_mask() const { return head_mask_; }
  uint32_t sor_mask() const { return kDisplaySorMask; }
  uint32_t supported_mask() const { return supported_mask_; }
  bool rm_backlight() const { return rm_backlight_; }   // step 4 succeeded: RM manages the backlight
  uint32_t output_count() const { return output_count_; }
  const NvGspDisplayOutput* output(uint32_t display_id) const;
  const NvGspDisplayOutput& output_at(uint32_t index) const { return outputs_[index]; }
  uint32_t root_handle() const { return root_class_ << 16; }
  uint32_t hotplug_event() const { return hotplug_event_; }
  uint32_t dp_irq_event() const { return dp_irq_event_; }

  // 12.3 steps 1 and 2: tells RM about the push buffer, then allocates the channel under the root object with handle
  // (class << 16) | instance and the PUT saved at its last free (0 the first time).
  [[nodiscard]] NvGspRmResult alloc_channel(NvGspDisplayChannelKind kind, uint32_t instance, const NvGspPushBuffer& pb);
  // 12.3 step 3: reads PUT from the channel's user area through `bar0` (not for the cursor), keeps it for the next allocation, and frees
  // the channel. A PUT outside the push buffer (a dead device reads all-ones) is not kept: the next allocation starts at 0.
  [[nodiscard]] NvGspRmResult free_channel(NvGspDisplayChannelKind kind, uint32_t instance, driver::IRegisterSpace& bar0);
  bool channel_allocated(NvGspDisplayChannelKind kind, uint32_t instance) const;
  uint32_t saved_put(NvGspDisplayChannelKind kind, uint32_t instance) const;
  // Forgets every saved PUT (a cold start rather than a resume).
  void forget_saved_puts();

 private:
  struct ChannelState {
    uint64_t pb_bytes = 0;
    uint32_t saved_put = 0;
    bool allocated = false;
  };
  ChannelState* channel(NvGspDisplayChannelKind kind, uint32_t instance);
  const ChannelState* channel(NvGspDisplayChannelKind kind, uint32_t instance) const;
  NvGspDisplayResult query_outputs();
  NvGspDisplayResult fail(NvGspDisplayStep step, const NvGspRmResult& rm, uint32_t display_id = 0);
  NvGspRmResult display_control(uint32_t cmd, ByteView params) { return client_.control(kDisplayCommonHandle, cmd, params); }

  NvGspRmClient& client_;
  NvGspInternal internal_;
  NvGspFamily family_;
  INvGspGpuMemory& memory_;

  bool up_ = false;
  bool inst_allocated_ = false, common_up_ = false, root_up_ = false;
  uint64_t inst_address_ = 0;
  uint32_t root_class_ = 0;
  uint32_t hotplug_event_ = 0, dp_irq_event_ = 0;
  NvGspDisplayStaticInfo static_info_;
  bool rm_backlight_ = false;
  uint32_t num_heads_ = 0, head_mask_ = 0, supported_mask_ = 0;
  uint32_t output_count_ = 0;
  NvGspDisplayOutput outputs_[kMaxDisplayIds];

  ChannelState core_;
  ChannelState windows_[kMaxDisplayWindows];
  ChannelState immediates_[kMaxDisplayWindows];
  ChannelState cursors_[kMaxDisplayHeads];
};

}  // namespace hardware::nv_gsp
