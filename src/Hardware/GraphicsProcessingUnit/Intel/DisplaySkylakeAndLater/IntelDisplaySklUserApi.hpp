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

// The Intel-specific kernel-to-user interface of docs/Hardware/Intel/DisplaySkylakeAndLater.md section 17 that the OS has a place for:
//
//   sprite colour key      I915_SET_SPRITE_COLORKEY (0x2B) and the obsolete I915_GET_SPRITE_COLORKEY (0x2A): the flag rules (none,
//                          destination, source; both or any other bit EINVAL), overlay planes only (ENOENT), destination keying only on
//                          plane 2 from version 9, and the plane state that carries the key to PLANE_KEYVAL / PLANE_KEYMAX (max [23:0]
//                          plus the plane alpha in [31:24]) / PLANE_KEYMSK (channel mask, alpha enable) through IntelDisplaySklPlane
//   CRC capture            the per-CRTC capture that display conformance tests compare output with: the sources "plane1".."plane7",
//                          "pipe" and "auto" (12.16.8), start and stop through IntelDisplaySklCrc, the CRC-done thread half that stores
//                          (frame, CRC) pairs in a per-pipe ring, and the reader that drains it
//   I915_GET_PIPE_FROM_CRTC_ID (0x25): the hardware pipe of a CRTC (ENOENT for one that does not exist)
//
// Errors are the negative Linux errno values the ioctls return (0 for success), so that the compatibility layer passes them through.
// Thread context: the colour key belongs to the mode set's thread; CRC capture is opened and read from any thread and fed by the
// interrupt thread half, serialised per pipe with a mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCrc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_display_skl {

namespace uapi {
inline constexpr int32_t kOk = 0, kEnoent = -2, kEinval = -22, kEbusy = -16, kEio = -5;
// Ioctl numbers (DRM_COMMAND_BASE 0x40 + nr).
inline constexpr uint32_t kDrmCommandBase = 0x40, kGetPipeFromCrtcId = 0x25, kGetSpriteColorkey = 0x2A, kSetSpriteColorkey = 0x2B;
// Colour key flags.
inline constexpr uint32_t kKeyNone = 1, kKeyDestination = 2, kKeySource = 4;
// PLANE_KEYMSK alpha enable, PLANE_KEYMAX alpha [31:24].
inline constexpr uint32_t kKeyMaskAlphaEnable = 1u << 31, kKeyMaxValueMask = 0xFFFFFF, kKeyMaxAlphaShift = 24;
}  // namespace uapi

// struct drm_intel_sprite_colorkey: five u32 in this order (20 bytes).
struct SpriteColorKey {
  uint32_t plane_id = 0;
  uint32_t min_value = 0;
  uint32_t channel_mask = 0;
  uint32_t max_value = 0;
  uint32_t flags = 0;
};
static_assert(sizeof(SpriteColorKey) == 20, "the ioctl structure is five u32");

// struct drm_i915_get_pipe_from_crtc_id: { u32 crtc_id; u32 pipe; }.
struct PipeFromCrtcId {
  uint32_t crtc_id = 0;
  uint32_t pipe = 0;
};
static_assert(sizeof(PipeFromCrtcId) == 8, "the ioctl structure is two u32");

// How the OS names planes and CRTCs: `plane_id` and `crtc_id` are object ids of the caller's mode-setting layer, resolved here to a
// pipe and a plane index (0 = plane 1, the primary). False for an id that names no plane / CRTC.
class IUserObjectIds {
 public:
  [[nodiscard]] virtual bool plane_of(uint32_t plane_id, uint8_t* pipe, uint8_t* plane) const = 0;
  [[nodiscard]] virtual bool pipe_of_crtc(uint32_t crtc_id, uint8_t* pipe) const = 0;

 protected:
  IUserObjectIds() = default;
  ~IUserObjectIds() = default;
};

// I915_SET_SPRITE_COLORKEY: checks `key` and, when it is valid, sets the key fields of `state` (the plane's next commit). `alpha` is the
// plane's alpha (0xFF opaque). 0 or a negative errno; on an error `state` is unchanged.
[[nodiscard]] int32_t set_sprite_colorkey(const DisplayInfo& info, const IUserObjectIds& ids, const SpriteColorKey& key, uint8_t alpha,
                                          PlaneState* state, uint8_t* pipe_out = nullptr, uint8_t* plane_out = nullptr);
// I915_GET_SPRITE_COLORKEY: obsolete; succeeds and leaves the structure as it is (section 17).
[[nodiscard]] int32_t get_sprite_colorkey(SpriteColorKey* key);
// I915_GET_PIPE_FROM_CRTC_ID.
[[nodiscard]] int32_t get_pipe_from_crtc_id(const IUserObjectIds& ids, PipeFromCrtcId* request);

// ------------------------------------------------------------------ CRC capture
// "plane1".."plane7", "pipe" (the pipe output, DMUX) and "auto" (the pipe output); false for any other name.
[[nodiscard]] bool parse_crc_source(StringView name, CrcSource* out);

struct CrcEntry {
  uint32_t frame = 0;   // the pipe's frame counter when the CRC was done
  uint32_t crc = 0;
};

class IntelDisplaySklCrcCapture {
 public:
  static constexpr uint32_t kEntries = 128;   // per pipe; the oldest entry is dropped when the reader falls behind

  IntelDisplaySklCrcCapture(IntelDisplaySklCrc& crc, const DisplayInfo& info) : crc_(crc), info_(info) {}

  // Starts capturing `source` on `pipe`: 0, -EINVAL for an unknown source name or pipe, -ENOENT for a plane the pipe does not have,
  // -EBUSY when a capture already runs on the pipe, -EIO when the device does not answer. The entries of an earlier capture are gone.
  [[nodiscard]] int32_t open(uint8_t pipe, StringView source);
  // Stops the capture (what was captured can still be read).
  void close(uint8_t pipe);
  bool capturing(uint8_t pipe) const;
  // The CRC-done interrupt of `pipe` (thread half), with the pipe's frame counter.
  void on_crc_done(uint8_t pipe, uint32_t frame);
  // Moves up to out.size() of the oldest entries into `out`; returns how many.
  [[nodiscard]] uint32_t read(uint8_t pipe, ArrayView<CrcEntry> out);
  // Entries lost because the ring was full since the capture was opened.
  uint32_t dropped(uint8_t pipe) const;

 private:
  struct alignas(kCacheLineBytes) PipeRing {
    mutable kernel::Mutex lock;
    bool open = false;
    uint32_t head = 0, count = 0, dropped = 0;
    CrcEntry entries[kEntries];
  };
  IntelDisplaySklCrc& crc_;
  DisplayInfo info_;
  PipeRing pipes_[4];
};

}  // namespace hardware::intel_display_skl
