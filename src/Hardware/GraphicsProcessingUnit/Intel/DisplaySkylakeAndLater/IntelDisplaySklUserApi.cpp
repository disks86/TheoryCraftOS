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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklUserApi.hpp"

namespace hardware::intel_display_skl {

using namespace uapi;

int32_t set_sprite_colorkey(const DisplayInfo& info, const IUserObjectIds& ids, const SpriteColorKey& key, uint8_t alpha, PlaneState* state,
                            uint8_t* pipe_out, uint8_t* plane_out) {
  // The flags first: only none / destination / source, and not destination and source together.
  if ((key.flags & ~(kKeyNone | kKeyDestination | kKeySource)) != 0) [[unlikely]] return kEinval;
  const bool destination = key.flags & kKeyDestination, source = key.flags & kKeySource;
  if (destination && source) [[unlikely]] return kEinval;
  // An overlay plane: one that exists on its pipe and is not the primary (plane 1).
  uint8_t pipe = 0, plane = 0;
  if (!ids.plane_of(key.plane_id, &pipe, &plane)) [[unlikely]] return kEnoent;
  if (!info.has_pipe(pipe) || plane >= info.planes_per_pipe[pipe] || plane == 0) [[unlikely]] return kEnoent;
  // Version 9+: destination keying only on plane 2 (against plane 1).
  if (destination && info.version >= 9 && plane != 1) [[unlikely]] return kEinval;
  if (!state) [[unlikely]] return kEinval;
  state->key = destination ? ColorKey::Destination : source ? ColorKey::Source : ColorKey::None;
  state->key_value = key.min_value;
  state->key_max = (key.max_value & kKeyMaxValueMask) | uint32_t(alpha) << kKeyMaxAlphaShift;
  state->key_mask = (key.channel_mask & ~kKeyMaskAlphaEnable) | (alpha < 0xFF ? kKeyMaskAlphaEnable : 0u);
  if (pipe_out) *pipe_out = pipe;
  if (plane_out) *plane_out = plane;
  return kOk;
}

int32_t get_sprite_colorkey(SpriteColorKey* key) {
  // Section 17: an obsolete entry that returns success without touching the structure (the structure is not even required).
  (void)key;
  return kOk;
}

int32_t get_pipe_from_crtc_id(const IUserObjectIds& ids, PipeFromCrtcId* request) {
  if (!request) [[unlikely]] return kEinval;
  uint8_t pipe = 0;
  if (!ids.pipe_of_crtc(request->crtc_id, &pipe)) [[unlikely]] return kEnoent;
  request->pipe = pipe;
  return kOk;
}

// ------------------------------------------------------------------ CRC capture
bool parse_crc_source(StringView name, CrcSource* out) {
  // The document lists the plane sources and the pipe output for version 9+; "auto" picks the pipe output, the source that covers
  // everything the pipe shows.
  if (name == StringView("pipe") || name == StringView("auto")) {
    *out = CrcSource::PipeOutput;
    return true;
  }
  if (name.size() == 6 && name.starts_with(StringView("plane"))) {
    const uint32_t digit = uint32_t(name.data()[5] - '1');
    if (digit < 7) {
      *out = CrcSource(digit);
      return true;
    }
  }
  return false;
}

int32_t IntelDisplaySklCrcCapture::open(uint8_t pipe, StringView source) {
  CrcSource s = CrcSource::PipeOutput;
  if (!parse_crc_source(source, &s)) [[unlikely]] return kEinval;
  if (pipe >= 4 || !info_.has_pipe(pipe)) [[unlikely]] return kEinval;
  PipeRing& ring = pipes_[pipe];
  kernel::ScopedMutex hold(ring.lock);
  if (ring.open) [[unlikely]] return kEbusy;
  ring.head = 0, ring.count = 0, ring.dropped = 0;
  switch (crc_.start(pipe, s)) {
    case CrcStatus::Ok: break;
    case CrcStatus::NoSuchPlane: return kEnoent;
    case CrcStatus::NoSuchPipe: return kEinval;
    case CrcStatus::DeviceNotAnswering: return kEio;
  }
  ring.open = true;
  return kOk;
}

void IntelDisplaySklCrcCapture::close(uint8_t pipe) {
  if (pipe >= 4) [[unlikely]] return;
  PipeRing& ring = pipes_[pipe];
  kernel::ScopedMutex hold(ring.lock);
  if (!ring.open) return;
  crc_.stop(pipe);
  ring.open = false;
}

bool IntelDisplaySklCrcCapture::capturing(uint8_t pipe) const {
  if (pipe >= 4) [[unlikely]] return false;
  kernel::ScopedMutex hold(pipes_[pipe].lock);
  return pipes_[pipe].open;
}

void IntelDisplaySklCrcCapture::on_crc_done(uint8_t pipe, uint32_t frame) {
  if (pipe >= 4) [[unlikely]] return;
  PipeRing& ring = pipes_[pipe];
  kernel::ScopedMutex hold(ring.lock);
  uint32_t value = 0;
  // done() also counts down the two invalid results after the start; a closed capture keeps nothing.
  if (!ring.open || !crc_.done(pipe, &value)) return;
  if (ring.count == kEntries) {
    ring.head = (ring.head + 1) % kEntries;   // the reader fell behind: the oldest goes
    --ring.count;
    ++ring.dropped;
  }
  ring.entries[(ring.head + ring.count) % kEntries] = CrcEntry{frame, value};
  ++ring.count;
}

uint32_t IntelDisplaySklCrcCapture::read(uint8_t pipe, ArrayView<CrcEntry> out) {
  if (pipe >= 4) [[unlikely]] return 0;
  PipeRing& ring = pipes_[pipe];
  kernel::ScopedMutex hold(ring.lock);
  uint32_t n = 0;
  for (CrcEntry& slot : out) {
    if (ring.count == 0) break;
    slot = ring.entries[ring.head];
    ring.head = (ring.head + 1) % kEntries;
    --ring.count;
    ++n;
  }
  return n;
}

uint32_t IntelDisplaySklCrcCapture::dropped(uint8_t pipe) const {
  if (pipe >= 4) [[unlikely]] return 0;
  kernel::ScopedMutex hold(pipes_[pipe].lock);
  return pipes_[pipe].dropped;
}

}  // namespace hardware::intel_display_skl
