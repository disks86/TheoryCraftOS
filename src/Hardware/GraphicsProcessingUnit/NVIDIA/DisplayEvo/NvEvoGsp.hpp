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

// The display when GSP-RM owns it (DisplayEvo.md 3.3, 14.4; GspRm.md section 12, written against that document because GspRm is a unit of
// the same wave).
//
// Under GSP-RM the register-level parts of this unit answer GspOwned (outputs, DP, HDMI, AUX, I2C, GPIO, backlight, the supervisor, engine
// init, the boot state), and the host sees only vblank (NvEvoInterrupt with gsp_rm). What stays the host's, and is here:
// - Bring-up through RM (GspRm.md 12.2): instance memory, NV04_DISPLAY_COMMON, the static information (windows present), the RM
//   backlight, manual DisplayPort, the heads, the four SORs, every display ID with its OR and connector, the hotplug and DP IRQ events,
//   and the root display object, in that order.
// - Channels (12.3): the push buffer description RM is told for every channel kind (address space, snooping, the 570 aperture and
//   subdevice), the channel object (handle class << 16 | instance, the initial PUT: 0, or the PUT read back before the last free), the
//   user areas and user channel IDs.
// - The display RAMHT (12.3 step 4): the context word (client, instance in 32-byte units, channel) and NVIDIA's hash with linear probing.
// - The connectors and EDIDs of the display IDs (12.2 step 8, 12.4 GET_EDID_V2), as an output list and an EDID source for the display
//   device (NvEvoDisplayDevice).
//
// INvEvoRmDisplay is the family unit's: it encodes each call as the RM control or allocation GspRm.md names (the structure layouts of
// both RM versions are in GspRm.R535Structures.md and GspRm.R570Structures.md) and decodes the reply. The mode set through RM (SOR
// assignment, DP link training, stream configuration, HDMI and audio controls of 12.4) is NvEvoRmOutputEngine (NvEvoRmOutput.hpp).
//
// Locking: NvEvoRmDisplay is used by the display's owner from one thread (RM calls sleep); NvEvoRmRamht is not shared.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// ---- Objects and channels (12.1 to 12.3) ----

inline constexpr uint32_t kNvEvoRmDisplayCommonClass = 0x73, kNvEvoRmDisplayCommonHandle = 0x00730000u;
inline constexpr uint32_t kNvEvoRmInstanceBytes = 0x10000;   // display instance memory: 64 KiB of VRAM
constexpr uint32_t nv_evo_rm_object_handle(uint32_t object_class, uint32_t instance) { return object_class << 16 | (instance & 0xffffu); }

// The RM version the push-buffer and channel parameters are laid out for (570.144 adds fields).
enum class NvEvoRmVersion : uint8_t { R535, R570 };

// The user channel ID (12.3): 0 core, 1 + w window w, 33 + w window-immediate w, 73 + h cursor h. BadArgument for an EVO-only kind, a
// window above 31 or a head above 7.
[[nodiscard]] NvEvoStatus nv_evo_rm_user_channel(NvEvoChannelKind kind, uint32_t index, uint32_t& out);
// The BAR0 offset of a user channel's area: 0x680000 for the core (64 KiB), 0x690000 + 0x1000 * (id - 1) for the others (windows at
// 0x690000, window-immediates at 0x6b0000, cursors at 0x6d8000).
constexpr uint32_t nv_evo_rm_user_area(uint32_t user_channel) { return user_channel == 0 ? 0x680000u : 0x690000u + (user_channel - 1u) * 0x1000u; }

// NV2080_CTRL_CMD_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER (12.3 step 1).
namespace rm_address_space {
inline constexpr uint32_t kSysmem = 1, kFbmem = 2;
}
namespace rm_target_aperture {
inline constexpr uint32_t kPhysNvm = 1, kPhysPci = 2, kPhysPciCoherent = 3;
}
struct NvEvoRmPushBuffer {
  uint32_t address_space = 0;
  bool cache_snoop = false;
  uint64_t physical = 0;
  uint32_t limit = 0;              // size - 1
  uint32_t hclass = 0;
  uint32_t channel_instance = 0;   // head or window
  bool valid = false;              // 0 for the cursor
  bool has_r570_fields = false;    // pbTargetAperture and subDeviceId are sent (570.144)
  uint32_t target_aperture = 0;
  uint32_t subdevice_id = 0;       // one-hot subdevice mask: 1
};
// The description of a channel's push buffer. The cursor has none: address and limit 0, valid 0 (and its memory is not looked at).
// BadArgument for a DMA channel with no bytes, more than 4 GiB, or a kind the chip lacks; Unsupported for a VM-addressed buffer (RM takes
// a physical address) and before TU102.
[[nodiscard]] NvEvoStatus nv_evo_rm_push_buffer(const NvEvoChip& chip, NvEvoRmVersion version, NvEvoChannelKind kind, uint32_t index, NvEvoMemory memory,
                                                uint64_t address, uint64_t bytes, NvEvoRmPushBuffer& out);

// The channel object (12.3 step 2): NV50VAIO_CHANNELDMA_ALLOCATION_PARAMETERS for the core, windows and window-immediates, ..._CHANNELPIO_
// for the cursor (instance only), under the root display object.
struct NvEvoRmChannelAlloc {
  uint32_t handle = 0;             // class << 16 | instance
  uint32_t hclass = 0;
  bool pio = false;
  uint32_t channel_instance = 0;
  uint32_t offset = 0;             // the initial PUT (DMA only)
  bool has_subdevice = false;      // 570.144: subDeviceId = 1 (DMA only)
  uint32_t subdevice_id = 0;
};
[[nodiscard]] NvEvoStatus nv_evo_rm_channel_alloc(const NvEvoChip& chip, NvEvoRmVersion version, NvEvoChannelKind kind, uint32_t index, uint32_t put,
                                                  NvEvoRmChannelAlloc& out);
// The PUT to pass as `offset` when the channel is allocated again (12.3 step 3): the first word of its user area. Unsupported for the
// cursor (PIO, no PUT); DeviceLost on all-ones.
[[nodiscard]] NvEvoStatus nv_evo_rm_read_put(driver::IRegisterSpace& bar0, NvEvoChannelKind kind, uint32_t index, uint32_t& put);

// ---- The display RAMHT (12.3 step 4) ----

inline constexpr uint32_t kNvEvoRmRamhtEntries = 1024, kNvEvoRmRamhtBytes = 0x2000;
// CLIENT_ID 13:0 = client & 0x3fff, INSTANCE 24:14 = object byte offset / 32, CHN 31:25. BadArgument for an object that is not 32-byte
// aligned, not past the table (0x2000) or not inside the 64 KiB, or a channel above 127.
[[nodiscard]] NvEvoStatus nv_evo_rm_ramht_context(uint32_t client, uint32_t object_offset, uint32_t channel, uint32_t& out);
// NVIDIA's first slot: the XOR of handle 9:0, 19:10, 29:20, (client 7:0 << 2 | handle 31:30), (channel 3:0 << 6 | client 13:8), channel 6:4.
constexpr uint32_t nv_evo_rm_ramht_hash(uint32_t handle, uint32_t client, uint32_t channel) {
  const uint32_t h = (handle & 0x3ffu) ^ (handle >> 10 & 0x3ffu) ^ (handle >> 20 & 0x3ffu) ^ ((client & 0xffu) << 2 | handle >> 30) ^
                     ((channel & 0xfu) << 6 | (client >> 8 & 0x3fu)) ^ (channel >> 4 & 0x7u);
  return h & 0x3ffu;
}

// The table at the start of the display instance memory (two words per entry: handle, context; a free entry is 0, 0).
class NvEvoRmRamht {
 public:
  // `table`: the 2048 words of the table (BadArgument from every call when shorter).
  explicit NvEvoRmRamht(ArrayView<uint32_t> table) : table_(table) {}
  // Binds `handle` of `client` for `channel` to the object at `object_offset`, probing linearly from the hash slot. BadArgument for handle
  // 0, a bad context or the same handle already bound for that client and channel; NoSpace when the table is full.
  [[nodiscard]] NvEvoStatus insert(uint32_t handle, uint32_t client, uint32_t channel, uint32_t object_offset);
  // The entry of `handle` for that client and channel, freed (handle 0, context 0). NotFound when there is none.
  [[nodiscard]] NvEvoStatus remove(uint32_t handle, uint32_t client, uint32_t channel);
  // The slot of the entry, or ~0u.
  uint32_t find(uint32_t handle, uint32_t client, uint32_t channel) const;

 private:
  bool usable() const { return table_.size() >= kNvEvoRmRamhtEntries * 2u; }
  ArrayView<uint32_t> table_;
};

// ---- RM display calls (12.2, 12.4) ----

namespace rm_or_type {
inline constexpr uint32_t kNone = 0, kDac = 1, kSor = 2, kPior = 3, kDsi = 5;
}
struct NvEvoRmOrInfo {
  uint32_t type = rm_or_type::kNone;
  uint32_t index = 0;
  uint32_t protocol = 0;    // NV0073_CTRL_SPECIFIC_OR_PROTOCOL_* (the SOR codes match 12.3.6; 0x10/0x11 DSI; ~0 unknown)
  uint32_t location = 0;    // 0 on chip
};
struct NvEvoRmConnector {
  uint32_t type = 0;        // NV0073 connector type, as RM reports it
  uint32_t location = 0;    // which connector of the board (displays on one connector share it)
};

// ---- Output control (GspRm.md 12.4; the bit fields from GspRm.Constants.md) ----

// NV0073_CTRL_CMD_DP_AUXCH_CTRL `cmd`: REQ_TYPE 1:0, I2C_MOT bit 2, TYPE bit 3 (1 native AUX, 0 I2C over AUX). The reply types are the
// AUX channel's (DisplayEvo.md 12.11.2): 0 ACK, 1 NACK, 2 DEFER, 4 I2C NACK, 8 I2C DEFER.
namespace rm_aux {
inline constexpr uint32_t kWrite = 0, kRead = 1, kWriteStatus = 2, kMot = 1u << 2, kNative = 1u << 3;
inline constexpr uint32_t kReplyAck = 0, kReplyNack = 1, kReplyDefer = 2, kReplyI2cNack = 4, kReplyI2cDefer = 8;
inline constexpr uint32_t kMaxBytes = 16;   // NV0073_CTRL_DP_AUXCH_MAX_DATA_SIZE
inline constexpr uint32_t kTries = 3;       // 12.4: a deferred transfer is tried up to 3 times
}  // namespace rm_aux
// NV0073_CTRL_CMD_DP_CTRL `cmd` bits.
namespace rm_dp_cmd {
inline constexpr uint32_t kSetLaneCount = 1u << 0, kSetLinkBw = 1u << 1, kDisableDownspread = 1u << 2, kMultiStream = 1u << 4,
                          kEnhancedFraming = 1u << 7, kPostLtAdjGranted = 1u << 10, kTrainPhyRepeater = 1u << 13, kFallbackConfig = 1u << 14,
                          kEnableFec = 1u << 15, kDisableLinkConfig = 1u << 31;
inline constexpr uint32_t kTries = 3;       // 12.4: each training is tried 3 times
}  // namespace rm_dp_cmd
// NV0073_CTRL_CMD_DP_CTRL `data`: SET_LANE_COUNT 4:0, SET_LINK_BW 15:8 (the DPCD rate code), SET_ENHANCED_FRAMING bit 18, TARGET 22:19 (0
// the sink, 1 + n PHY repeater n).
constexpr uint32_t nv_evo_rm_dp_data(uint32_t lanes, uint32_t bw, bool enhanced_framing, uint32_t target) {
  return (lanes & 0x1fu) | (bw & 0xffu) << 8 | uint32_t{enhanced_framing} << 18 | (target & 0xfu) << 19;
}
struct NvEvoRmDpCtrl {
  uint32_t cmd = 0;
  uint32_t data = 0;            // in: the request; out: what RM set
  uint32_t err = 0;             // out: non-zero when the training failed
  uint32_t retry_time_ms = 0;
};
// NV0073_CTRL_CMD_DP_CONFIG_STREAM of a single stream (bMST 0, the SST fields).
struct NvEvoRmDpStream {
  uint32_t head = 0;
  uint32_t sor = 0;
  uint32_t link = 0;            // dpLink: 0 sublink A, 1 sublink B
  uint32_t h_blank_symbols = 0;
  uint32_t v_blank_symbols = 0;
  bool enhanced_framing = false;
  uint32_t tu_size = 64;
  uint32_t watermark = 0;
};

class INvEvoRmDisplay {
 public:
  // NV2080_CTRL_CMD_INTERNAL_DISPLAY_WRITE_INST_MEM: the instance memory (FBMEM, write-combined).
  [[nodiscard]] virtual NvEvoStatus write_instance_memory(uint64_t address, uint64_t bytes) = 0;
  // An object under the device (NV04_DISPLAY_COMMON) or the root display object.
  [[nodiscard]] virtual NvEvoStatus alloc_object(uint32_t handle, uint32_t object_class) = 0;
  [[nodiscard]] virtual NvEvoStatus free_object(uint32_t handle) = 0;
  // NV2080_CTRL_CMD_INTERNAL_DISPLAY_GET_STATIC_INFO: windowPresentMask.
  [[nodiscard]] virtual NvEvoStatus static_info(uint32_t& window_present_mask) = 0;
  // NV2080_CTRL_CMD_INTERNAL_INIT_BRIGHTC_STATE_LOAD: Unsupported for NV_ERR_NOT_SUPPORTED (no RM-managed backlight).
  [[nodiscard]] virtual NvEvoStatus load_backlight() = 0;
  // NV0073_CTRL_CMD_DP_SET_MANUAL_DISPLAYPORT.
  [[nodiscard]] virtual NvEvoStatus set_manual_displayport() = 0;
  // NV0073_CTRL_CMD_SYSTEM_GET_NUM_HEADS, then NV0073_CTRL_CMD_SPECIFIC_GET_ALL_HEAD_MASK.
  [[nodiscard]] virtual NvEvoStatus heads(uint32_t& count, uint32_t& mask) = 0;
  // NV0073_CTRL_CMD_SYSTEM_GET_SUPPORTED: the display-ID mask.
  [[nodiscard]] virtual NvEvoStatus supported_displays(uint32_t& mask) = 0;
  // NV0073_CTRL_CMD_SPECIFIC_OR_GET_INFO and _GET_CONNECTOR_DATA of one display ID (one bit).
  [[nodiscard]] virtual NvEvoStatus or_info(uint32_t display, NvEvoRmOrInfo& out) = 0;
  [[nodiscard]] virtual NvEvoStatus connector(uint32_t display, NvEvoRmConnector& out) = 0;
  // The NV01_EVENT_KERNEL_CALLBACK_EX objects for NV2080_NOTIFIERS_HOTPLUG and _DP_IRQ, enabled (GspRm.md 14.3).
  [[nodiscard]] virtual NvEvoStatus enable_events() = 0;
  [[nodiscard]] virtual NvEvoStatus register_push_buffer(const NvEvoRmPushBuffer& push) = 0;
  [[nodiscard]] virtual NvEvoStatus alloc_channel(const NvEvoRmChannelAlloc& channel) = 0;
  // NV0073_CTRL_CMD_SYSTEM_GET_CONNECT_STATE over `mask`.
  [[nodiscard]] virtual NvEvoStatus connect_state(uint32_t mask, uint32_t& connected) = 0;
  // NV0073_CTRL_CMD_SPECIFIC_GET_EDID_V2: the bytes copied into `out` (0: none).
  virtual uint32_t edid(uint32_t display, ByteView out) = 0;

  // --- Output control (12.4)
  // NV0073_CTRL_CMD_DFP_ASSIGN_SOR for `display`: `exclude_mask` the SORs in use by other heads (sorExcludeMask), `audio` the audio flag
  // (FLAGS_AUDIO_OPTIMAL); `sor` the SOR the reply's sorAssignListWithTag gives the display.
  [[nodiscard]] virtual NvEvoStatus dfp_assign_sor(uint32_t display, uint32_t exclude_mask, bool audio, uint32_t& sor) = 0;
  // NV0073_CTRL_CMD_DP_AUXCH_CTRL, one transfer of at most 16 bytes: `size` the bytes asked for (in) and moved (out), `data` the bytes
  // (written from, read into), `reply` the reply type. The implementer encodes the size as RM wants it.
  [[nodiscard]] virtual NvEvoStatus dp_aux(uint32_t display, uint32_t cmd, uint32_t address, ByteView data, uint32_t& size, uint32_t& reply) = 0;
  // NV0073_CTRL_CMD_DP_CTRL: link training of `display` (`io.err`, `io.data` from the reply).
  [[nodiscard]] virtual NvEvoStatus dp_ctrl(uint32_t display, NvEvoRmDpCtrl& io) = 0;
  // NV0073_CTRL_CMD_DP_GET_CAPS of SOR `sor`: bHasIncreasedWatermarkLimits.
  [[nodiscard]] virtual NvEvoStatus dp_caps(uint32_t sor, bool& increased_watermark) = 0;
  // NV0073_CTRL_CMD_DP_CONFIG_STREAM (SST).
  [[nodiscard]] virtual NvEvoStatus dp_config_stream(const NvEvoRmDpStream& stream) = 0;
  // NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_ENABLE.
  [[nodiscard]] virtual NvEvoStatus hdmi_enable(uint32_t display, bool enable) = 0;
  // NV0073_CTRL_CMD_DFP_SET_ELD_AUDIO_CAPS: the ELD (at most 96 bytes), CTRL_PD (`present`) and CTRL_ELDV (`eld` not empty).
  [[nodiscard]] virtual NvEvoStatus eld_audio_caps(uint32_t display, ConstByteView eld, bool present) = 0;
  // NV0073_CTRL_CMD_DFP_SET_AUDIO_ENABLE.
  [[nodiscard]] virtual NvEvoStatus audio_enable(uint32_t display, bool enable) = 0;

 protected:
  INvEvoRmDisplay() = default;
  ~INvEvoRmDisplay() = default;
};

inline constexpr uint32_t kNvEvoRmMaxDisplays = 32;

struct NvEvoRmDisplayInfo {
  uint32_t id = 0;   // the display-ID bit
  NvEvoRmOrInfo or_info;
  NvEvoRmConnector connector;
};

struct NvEvoRmBringUp {
  uint64_t instance_address = 0;   // 64 KiB of VRAM for the display instance memory
};

// The GSP-RM display of one GPU: bring-up, channels, and the displays as an output list (DCB-shaped: type, connector) and an EDID source.
class NvEvoRmDisplay final : public INvEvoOutputList, public INvEvoEdidSource {
 public:
  NvEvoRmDisplay(INvEvoRmDisplay& rm, const NvEvoChip& chip, NvEvoRmVersion version) : rm_(rm), chip_(chip), version_(version) {}

  // The steps of GspRm.md 12.2 in order (the interrupt hook of step 11 is the family unit's). The first failure is returned and the rest
  // is not done, except that a missing RM backlight (Unsupported) is not a failure; a failure after the common object frees that object
  // again and leaves no displays. Unsupported before TU102 and when the chip has no
  // display classes; BadArgument when RM reports more heads than NVDisplay has.
  [[nodiscard]] NvEvoStatus bring_up(const NvEvoRmBringUp& params);
  // One channel (12.3 steps 1 and 2): the push buffer description, then the channel object with `put` as its initial PUT.
  [[nodiscard]] NvEvoStatus create_channel(NvEvoChannelKind kind, uint32_t index, NvEvoMemory memory, uint64_t address, uint64_t bytes, uint32_t put);
  // Teardown or suspend (12.3 step 3): the PUT read back (DMA channels; 0 for the cursor), then the object freed.
  [[nodiscard]] NvEvoStatus destroy_channel(driver::IRegisterSpace& bar0, NvEvoChannelKind kind, uint32_t index, uint32_t& put);
  // Which displays have a monitor (connect state over every display).
  [[nodiscard]] NvEvoStatus connected(uint32_t& mask);

  uint32_t display_count() const { return count_; }
  const NvEvoRmDisplayInfo* display(uint32_t index) const { return index < count_ ? &displays_[index] : nullptr; }
  uint32_t head_mask() const { return head_mask_; }
  uint32_t window_mask() const { return window_mask_; }
  uint32_t sor_mask() const { return 0xfu; }   // 12.2 step 7: four SORs
  bool rm_backlight() const { return rm_backlight_; }
  uint32_t root_handle() const { return nv_evo_rm_object_handle(chip_.classes.root, 0); }

  // --- INvEvoOutputList: display i as a DCB-shaped entry (DAC: CRT; SOR: LVDS, TMDS or DP from the protocol; PIOR: TMDS off chip),
  // the connector index from RM's connector location, no CCB bus (the EDID is RM's).
  uint32_t output_count() const override { return count_; }
  bool output(uint32_t index, NvEvoDcbOutput& out) const override;
  // --- INvEvoEdidSource: GET_EDID_V2 of display `index`.
  uint32_t read_edid(uint32_t index, const NvEvoDcbOutput& output, ByteView out) override;

 private:
  // Steps 3 to 9 of the bring-up (everything after the common object); bring_up() undoes the common object when they fail.
  [[nodiscard]] NvEvoStatus bring_up_displays();

  INvEvoRmDisplay& rm_;
  NvEvoChip chip_;
  NvEvoRmVersion version_;
  NvEvoRmDisplayInfo displays_[kNvEvoRmMaxDisplays];
  uint32_t count_ = 0;
  uint32_t head_mask_ = 0;
  uint32_t window_mask_ = 0;
  bool rm_backlight_ = false;
};

}  // namespace hardware::nv_evo
