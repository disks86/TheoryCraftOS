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

#include "Network/Vpn/OpenVpn/OpenVpnFragment.hpp"

namespace network::vpn::openvpn {

namespace {
constexpr uint32_t kTypeMask = 0x3, kSeqShift = 2, kSeqMask = 0xFF, kIdShift = 10, kIdMask = 0x1F, kSizeShift = 15, kSizeMask = 0x3FFF;
constexpr uint32_t kSizeRoundShift = 2, kSizeRoundMask = (1u << kSizeRoundShift) - 1;
constexpr uint32_t kSeqIds = 256;
constexpr uint32_t kMapMask = 0xFFFFFFFFu;

// modulo_subtract(a, b, 256): the distance from b to a, in -128..127.
int32_t sequence_distance(uint32_t a, uint32_t b) {
  int32_t d = static_cast<int32_t>(a) - static_cast<int32_t>(b);
  d += d < -static_cast<int32_t>(kSeqIds / 2) ? static_cast<int32_t>(kSeqIds) : 0;
  d -= d >= static_cast<int32_t>(kSeqIds / 2) ? static_cast<int32_t>(kSeqIds) : 0;
  return d;
}
}  // namespace

uint32_t fragment_header(uint32_t type, uint32_t seq_id, uint32_t frag_id, uint32_t frag_size) {
  uint32_t flags = (type & kTypeMask) | ((seq_id & kSeqMask) << kSeqShift) | ((frag_id & kIdMask) << kIdShift);
  if (type == kFragYesLast) flags |= ((frag_size >> kSizeRoundShift) & kSizeMask) << kSizeShift;   // (WHOLE and NOTLAST: the extra bits, unused: 0)
  return flags;
}

uint32_t optimal_fragment_size(uint32_t length, uint32_t max_fragment) {
  const uint32_t aligned = max_fragment & ~kSizeRoundMask;
  if (aligned == 0) [[unlikely]] return 0;
  const uint32_t div = length / aligned, mod = length % aligned;
  if (div > 0 && mod > 0 && mod < aligned * 3 / 4) {
    const uint32_t even = (max_fragment - (max_fragment - mod) / (div + 1) + kSizeRoundMask) & ~kSizeRoundMask;
    return even < aligned ? even : aligned;
  }
  return aligned;
}

bool FragmentSender::start_piece(uint32_t header, ConstByteView part) {
  piece_.clear();
  const uint8_t h[4] = {static_cast<uint8_t>(header >> 24), static_cast<uint8_t>(header >> 16), static_cast<uint8_t>(header >> 8), static_cast<uint8_t>(header)};
  return piece_.append(ConstByteView(h)) && piece_.append(part);
}

void FragmentReassembler::reset() {
  for (Slot& s : slots_) s.defined = false;
  index_ = 0;
  seq_id_ = 0;
}

uint32_t FragmentReassembler::pending() const {
  uint32_t n = 0;
  for (const Slot& s : slots_) n += s.defined;
  return n;
}

FragmentReassembler::Slot& FragmentReassembler::slot_for(uint32_t seq_id) {
  // fragment_list_get_buf()
  int32_t diff = sequence_distance(seq_id, seq_id_);
  if (diff >= static_cast<int32_t>(kFragmentBuffers) || -diff >= static_cast<int32_t>(kFragmentBuffers)) {
    for (Slot& s : slots_) s.defined = false;
    index_ = 0;
    seq_id_ = seq_id;
    diff = 0;
  }
  for (; diff > 0; --diff) {
    index_ = (index_ + 1) % kFragmentBuffers;
    slots_[index_].defined = false;
    seq_id_ = (seq_id_ + 1) % kSeqIds;
  }
  // (diff is now 0 or negative, above -kFragmentBuffers)
  const uint32_t at = (index_ + kFragmentBuffers + static_cast<uint32_t>(diff + static_cast<int32_t>(kFragmentBuffers))) % kFragmentBuffers;
  return slots_[at];
}

FragmentReassembler::Result FragmentReassembler::incoming(ConstByteView packet, uint64_t now, ConstByteView* out) {
  if (packet.size() < kFragmentHeaderBytes) [[unlikely]] return Result::Error;   // "flags not found"
  const uint32_t flags = static_cast<uint32_t>(packet[0]) << 24 | static_cast<uint32_t>(packet[1]) << 16 | static_cast<uint32_t>(packet[2]) << 8 | packet[3];
  const ConstByteView data = packet.subview(kFragmentHeaderBytes);
  const uint32_t type = flags & kTypeMask;
  if (type == kFragWhole) {
    if (flags & ((kSeqMask << kSeqShift) | (kIdMask << kIdShift))) [[unlikely]] return Result::Error;   // "spurious FRAG_WHOLE flags"
    *out = data;
    return Result::Packet;
  }
  if (type == kFragTest) [[unlikely]] return Result::Error;   // "FRAG_TEST not implemented" (OpenVPN 2.6 does not either)
  const uint32_t seq_id = (flags >> kSeqShift) & kSeqMask, n = (flags >> kIdShift) & kIdMask;
  const uint32_t size = type == kFragYesLast ? ((flags >> kSizeShift) & kSizeMask) << kSizeRoundShift : static_cast<uint32_t>(data.size());
  Slot& slot = slot_for(seq_id);
  if (size & kSizeRoundMask) [[unlikely]] return Result::Error;   // "bad fragment size"
  if (!slot.defined || slot.max_frag_size != size) {
    if (!slot.data) {
      slot.data = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
      if (!slot.data) [[unlikely]] return Result::Error;
    }
    slot.defined = true;
    slot.max_frag_size = size;
    slot.map = 0;
    slot.data->clear();
  }
  // buf_copy_range(&frag->buf, n * size, buf, 0, len): the fragment's bytes at their place, the buffer as long as the furthest of them
  const uint64_t offset = static_cast<uint64_t>(n) * size;
  if (offset > max_packet_ || data.size() > max_packet_ - offset) [[unlikely]] {
    slot.defined = false;
    return Result::Error;   // "fragment buffer overflow"
  }
  ByteBuffer& buffer = *slot.data;
  const uint64_t end = offset + data.size();
  if (end > buffer.size() && !buffer.put_zeros(end - buffer.size())) [[unlikely]] {
    slot.defined = false;
    return Result::Error;
  }
  buffer.writable_view().subview(offset, data.size()).copy_from(data);
  slot.map |= (type == kFragYesLast ? kMapMask : 1u) << n;
  slot.timestamp = now;
  if (slot.map != kMapMask) return Result::Pending;
  slot.defined = false;
  *out = buffer.view();
  return Result::Packet;
}

void FragmentReassembler::housekeeping(uint64_t now) {
  if (now < next_wakeup_) return;
  next_wakeup_ = now + kFragmentWakeupSeconds;
  for (Slot& s : slots_)
    if (s.defined && s.timestamp + kFragmentTtlSeconds <= now) s.defined = false;   // "FRAG TTL expired"
}

}  // namespace network::vpn::openvpn
