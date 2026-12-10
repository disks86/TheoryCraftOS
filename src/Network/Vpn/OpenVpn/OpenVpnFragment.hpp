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

// OpenVPN's own fragmentation of data packets (--fragment, fragment.c of OpenVPN 2.6). Each packet on the data channel, after
// compression and before encryption, carries a 4-byte big-endian header:
//   bits 0-1   the type: FRAG_WHOLE (0, the packet is not cut), FRAG_YES_NOTLAST (1), FRAG_YES_LAST (2), FRAG_TEST (3, never sent)
//   bits 2-9   the sequence id of the cut packet (0-255, one more for each packet that is cut)
//   bits 10-14 the fragment's number within it (0-31)
//   bits 15-28 (FRAG_YES_LAST only) the size of the other fragments, divided by 4
// A packet larger than the largest fragment is cut into fragments of optimal_fragment_size() bytes (the last one shorter); the receiver
// keeps 25 packets being put together, by sequence id, and drops one that is not complete within 10 seconds.
#pragma once
#include "Utility/UniquePointer.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network::vpn::openvpn {

constexpr uint32_t kFragmentHeaderBytes = 4;
constexpr uint32_t kFragWhole = 0, kFragYesNotLast = 1, kFragYesLast = 2, kFragTest = 3;
constexpr uint32_t kMaxFragments = 32;          // MAX_FRAGS
constexpr uint32_t kFragmentBuffers = 25;       // N_FRAG_BUF
constexpr uint32_t kFragmentTtlSeconds = 10;    // FRAG_TTL_SEC
constexpr uint32_t kFragmentWakeupSeconds = 5;  // FRAG_WAKEUP_INTERVAL

// The header for a fragment of `type` (seq_id, frag_id and size are masked to their fields as OpenVPN does).
uint32_t fragment_header(uint32_t type, uint32_t seq_id, uint32_t frag_id, uint32_t frag_size);
// The size of each fragment (but the last) a packet of `length` bytes is cut into when no fragment may be larger than `max_fragment`
// (optimal_fragment_size(): a multiple of 4, chosen so that the last fragment is not much smaller than the others).
uint32_t optimal_fragment_size(uint32_t length, uint32_t max_fragment);

// Cuts outgoing packets.
class FragmentSender {
 public:
  explicit FragmentSender(allocators::IAllocator& allocator) : piece_(allocator) {}
  void reset() { seq_id_ = 0; }
  // Hands `packet` to emit(ConstByteView fragment) as one FRAG_WHOLE packet when it fits `max_fragment` bytes (not counting the header),
  // else as fragments. False if the packet needs more than 32 fragments, memory ran out, or emit() returned false.
  template <typename Emit>
  [[nodiscard]] bool send(ConstByteView packet, uint32_t max_fragment, Emit&& emit) {
    if (packet.size() <= max_fragment) return start_piece(fragment_header(kFragWhole, 0, 0, 0), packet) && emit(piece_.view());
    if (max_fragment < 4) [[unlikely]] return false;
    const uint32_t size = optimal_fragment_size(static_cast<uint32_t>(packet.size()), max_fragment);
    if (packet.size() > static_cast<uint64_t>(size) * kMaxFragments) [[unlikely]] return false;   // "too many fragments would be required"
    seq_id_ = (seq_id_ + 1) & 0xFF;
    uint32_t id = 0;
    for (uint64_t at = 0; at < packet.size(); at += size, ++id) {
      const bool last = packet.size() - at <= size;
      const ConstByteView part = packet.subview(at, last ? packet.size() - at : size);
      if (!start_piece(fragment_header(last ? kFragYesLast : kFragYesNotLast, seq_id_, id, size), part) || !emit(piece_.view())) [[unlikely]] return false;
    }
    return true;
  }
  uint32_t sequence() const { return seq_id_; }

 private:
  [[nodiscard]] bool start_piece(uint32_t header, ConstByteView part);
  ByteBuffer piece_;
  uint32_t seq_id_ = 0;
};

// Puts incoming fragments together.
class FragmentReassembler {
 public:
  enum class Result : uint8_t {
    Packet,    // *out is a whole packet (a FRAG_WHOLE one, or the last missing fragment of one came)
    Pending,   // a fragment was kept: nothing to hand on yet
    Error,     // malformed (no header, spurious FRAG_WHOLE flags, a bad fragment size, FRAG_TEST, an overflow): dropped
  };
  // `max_packet`: the largest packet fragments may make up.
  FragmentReassembler(allocators::IAllocator& allocator, uint32_t max_packet) : allocator_(allocator), max_packet_(max_packet) {}
  // Forgets every packet being put together.
  void reset();
  // Takes one decrypted data-channel payload. *out stays valid until the next call.
  [[nodiscard]] Result incoming(ConstByteView packet, uint64_t now_seconds, ConstByteView* out);
  // fragment_wakeup(): every kFragmentWakeupSeconds, drops the packets not complete kFragmentTtlSeconds after their last fragment came.
  void housekeeping(uint64_t now_seconds);
  // Packets being put together now.
  uint32_t pending() const;

 private:
  struct Slot {
    bool defined = false;
    uint32_t max_frag_size = 0, map = 0;
    uint64_t timestamp = 0;
    UniquePointer<ByteBuffer> data;   // (made on first use, kept for the next packet)
  };
  Slot& slot_for(uint32_t seq_id);

  allocators::IAllocator& allocator_;
  uint32_t max_packet_;
  Slot slots_[kFragmentBuffers];
  uint32_t index_ = 0, seq_id_ = 0;
  uint64_t next_wakeup_ = 0;
};

}  // namespace network::vpn::openvpn
