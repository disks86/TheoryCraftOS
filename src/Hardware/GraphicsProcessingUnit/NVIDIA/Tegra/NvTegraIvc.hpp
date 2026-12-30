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

// One end of a Tegra IVC channel (docs/Hardware/Nvidia/Tegra.Display234.md 5.8): the queue format the CPU and the Display Controller Engine share in
// DRAM. A channel is two queues, one written by each end. A queue is a 128-byte header (the writer's frame count and handshake state in the first
// 64-byte line, the reader's frame count in the second) followed by `frames` frames of `frame_bytes` bytes (a multiple of 64). A frame holds one message
// behind a {u32 length} header.
//
// The handshake (the reset protocol of mainline drivers/firmware/tegra/ivc.c, which the document names as the format; the transition table is recorded as
// a fact taken from there in docs/Hardware/Status/Nvidia/Tegra.md): an end that resets moves to SYNC; seeing the peer in SYNC, an end clears the counters
// it owns and moves to ACK; in SYNC and seeing the peer in ACK, it clears them and is ESTABLISHED; in ACK and seeing the peer in ACK or ESTABLISHED it is
// ESTABLISHED. Every transition must be signalled to the peer (the caller rings the channel's mailbox when a call returns `true`).
//
// The memory is shared with a device that may write anything: every counter and length read from it is checked before it is used, and a queue whose
// counters say more frames are in flight than exist is reported as corrupt (the caller resets the channel).
//
// Not thread-safe: the owner serializes calls (one mutex per channel in NvTegraDce).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_tegra {

namespace ivc {
inline constexpr uint32_t kAlign = 64;
inline constexpr uint32_t kHeaderBytes = 128;
inline constexpr uint32_t kTxCountOffset = 0;    // the writer's frame count (first line)
inline constexpr uint32_t kTxStateOffset = 4;    // the writer's handshake state (first line)
inline constexpr uint32_t kRxCountOffset = 64;   // the reader's frame count (second line)
inline constexpr uint32_t kMessageHeaderBytes = 4;   // {u32 length}
enum State : uint32_t { kEstablished = 0, kSync = 1, kAck = 2 };

// The bytes of one queue: the header and the frames. 0 when the shape is invalid (frame size not a non-zero multiple of 64, no frames, or too large).
constexpr uint64_t queue_bytes(uint32_t frame_bytes, uint32_t frames) {
  if (frame_bytes == 0 || frame_bytes % kAlign != 0 || frames == 0 || frames > 0xFFFF) return 0;
  return kHeaderBytes + uint64_t{frame_bytes} * frames;
}
}  // namespace ivc

class NvTegraIvc {
 public:
  enum class Result : uint8_t {
    Ok,
    NotEstablished,   // the handshake has not finished (or the peer reset the channel)
    WouldBlock,       // write: every frame is in flight; read: nothing to read
    TooLarge,         // write: the message does not fit a frame; read: the caller's buffer is too small (the frame stays queued)
    Corrupt,          // the shared counters or a length are impossible: the channel must be reset
  };

  // `rx` is the queue this end reads (the peer writes it), `tx` the queue this end writes; each exactly ivc::queue_bytes(frame_bytes, frames) bytes,
  // 64-byte aligned, distinct and not overlapping. False (nothing kept): a bad shape. The state is left as the memory says (call reset()).
  [[nodiscard]] bool initialize(ByteView rx, ByteView tx, uint32_t frame_bytes, uint32_t frames);
  bool initialized() const { return frames_ != 0; }
  void clear() { *this = NvTegraIvc(); }

  // Starts the handshake: this end goes to SYNC. The caller signals the peer.
  void reset();
  // Takes the next handshake step from what the peer shows. True: this end's state changed and the peer must be signalled.
  [[nodiscard]] bool notified();
  bool established() const;

  // Writes `message` into the next free frame (behind its length) and hands it to the peer. The caller signals the peer on Ok.
  [[nodiscard]] Result write(ConstByteView message);
  // Copies the next message into `out` and frees its frame; `*length` is its size. The caller signals the peer on Ok (it may wait for a free frame).
  [[nodiscard]] Result read(ByteView out, uint32_t* length);
  // Whether a frame is waiting to be read (false also when not established or corrupt).
  bool can_read() const;

  uint32_t max_message_bytes() const { return frame_bytes_ > ivc::kMessageHeaderBytes ? frame_bytes_ - ivc::kMessageHeaderBytes : 0; }
  uint32_t frame_bytes() const { return frame_bytes_; }
  uint32_t frames() const { return frames_; }

 private:
  // Frames in flight in a queue (writer count - reader count), or an impossible value above frames_.
  uint32_t in_flight(ByteView queue) const;
  ByteView frame(ByteView queue, uint32_t index) const;

  ByteView rx_, tx_;
  uint32_t frame_bytes_ = 0, frames_ = 0;
  uint32_t tx_position_ = 0, rx_position_ = 0;   // the next frame this end writes / reads
};

}  // namespace hardware::nv_tegra
