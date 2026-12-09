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

#include "Network/Vpn/OpenVpn/OpenVpnProtocol.hpp"
#include "Media/Lz4.hpp"
#include "Media/Lzo.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::openvpn {

// ------------------------------------------------------------------------------------------------ control packets

bool parse_control(uint8_t op_byte, const uint8_t session[kSessionIdBytes], ConstByteView rest, ControlPacket* out) {
  out->opcode = op_byte >> 3;
  out->key_id = op_byte & 7;
  for (uint32_t i = 0; i < kSessionIdBytes; ++i) out->session[i] = session[i];
  ByteReader r(rest);
  const uint8_t count = r.u8();
  if (!r.ok() || count > kMaxAcksInAck) [[unlikely]] return false;
  out->ack_count = count;
  for (uint32_t i = 0; i < count; ++i) out->acks[i] = r.be32();
  if (count) {
    const ConstByteView remote = r.take(kSessionIdBytes);
    if (!r.ok()) [[unlikely]] return false;
    for (uint32_t i = 0; i < kSessionIdBytes; ++i) out->remote_session[i] = remote[i];
  }
  out->has_message_id = out->opcode != kAckV1;
  if (out->has_message_id) out->message_id = r.be32();
  if (!r.ok()) [[unlikely]] return false;
  out->payload = rest.subview(r.position());
  // a P_ACK_V1 carries nothing else, and at least one ack
  if (out->opcode == kAckV1 && (count == 0 || !out->payload.empty())) [[unlikely]] return false;
  return true;
}

bool build_control_rest(uint8_t opcode, const uint32_t* acks, uint32_t ack_count, ConstByteView remote_session, uint32_t message_id, ConstByteView payload,
                        ByteBuffer* out) {
  if (ack_count > kMaxAcksInAck || (ack_count && remote_session.size() != kSessionIdBytes)) [[unlikely]] return false;
  bool ok = out->put8(static_cast<uint8_t>(ack_count));
  for (uint32_t i = 0; i < ack_count; ++i) {
    const uint8_t b[4] = {static_cast<uint8_t>(acks[i] >> 24), static_cast<uint8_t>(acks[i] >> 16), static_cast<uint8_t>(acks[i] >> 8), static_cast<uint8_t>(acks[i])};
    ok = ok && out->append(ConstByteView(b));
  }
  if (ack_count) ok = ok && out->append(remote_session);
  if (opcode != kAckV1) {
    const uint8_t b[4] = {static_cast<uint8_t>(message_id >> 24), static_cast<uint8_t>(message_id >> 16), static_cast<uint8_t>(message_id >> 8),
                          static_cast<uint8_t>(message_id)};
    ok = ok && out->append(ConstByteView(b)) && out->append(payload);
  }
  return ok;
}

// ------------------------------------------------------------------------------------------------ reliability layer

bool Reliable::can_send() const {
  for (const Out& o : out_)
    if (!o.used) return true;
  return false;
}

bool Reliable::send(uint8_t opcode, ConstByteView payload, uint64_t now_ms) {
  if (payload.size() > kMaxPayload) [[unlikely]] return false;
  for (Out& o : out_) {
    if (o.used) continue;
    o.used = true;
    o.sent = false;
    o.opcode = opcode;
    o.id = next_send_id_++;
    o.timeout_ms = kInitialTimeoutMs;
    o.next_ms = now_ms;
    o.length = static_cast<uint32_t>(payload.size());
    ByteView(o.payload).first(payload.size()).copy_from(payload);
    return true;
  }
  return false;
}

void Reliable::acknowledged(uint32_t id) {
  for (Out& o : out_)
    if (o.used && o.id == id) o.used = false;
}

bool Reliable::all_acknowledged() const {
  for (const Out& o : out_)
    if (o.used) return false;
  return true;
}

void Reliable::add_ack(uint32_t id) {
  for (uint32_t i = 0; i < ack_count_; ++i)
    if (acks_[i] == id) return;
  if (ack_count_ == kMaxPendingAcks) {   // (the oldest goes: the peer resends and gets it acknowledged again)
    for (uint32_t i = 1; i < ack_count_; ++i) acks_[i - 1] = acks_[i];
    --ack_count_;
  }
  acks_[ack_count_++] = id;
}

bool Reliable::received(uint32_t id, uint8_t opcode, ConstByteView payload) {
  if (payload.size() > kMaxPayload) [[unlikely]] return false;
  if (id < next_receive_id_) {   // seen and handed on before: the ack was lost
    add_ack(id);
    return true;
  }
  if (id - next_receive_id_ >= kReceiveWindow) [[unlikely]] return false;
  add_ack(id);
  for (const In& i : in_)
    if (i.used && i.id == id) return true;
  for (In& i : in_) {
    if (i.used) continue;
    i.used = true;
    i.id = id;
    i.opcode = opcode;
    i.length = static_cast<uint32_t>(payload.size());
    ByteView(i.payload).first(payload.size()).copy_from(payload);
    return true;
  }
  return true;   // (cannot happen: the window is as large as the buffers)
}

bool Reliable::next_in_order(uint8_t* opcode, ByteBuffer* payload) {
  for (In& i : in_) {
    if (!i.used || i.id != next_receive_id_) continue;
    payload->clear();
    if (!payload->append(ConstByteView(i.payload, i.length))) [[unlikely]] return false;
    *opcode = i.opcode;
    i.used = false;
    ++next_receive_id_;
    return true;
  }
  return false;
}

int Reliable::due(uint64_t now_ms) const {
  // the lowest id first: the peer hands messages on in order
  int best = -1;
  for (uint32_t s = 0; s < kSendWindow; ++s) {
    const Out& o = out_[s];
    if (!o.used || o.next_ms > now_ms) continue;
    if (best < 0 || o.id < out_[best].id) best = static_cast<int>(s);
  }
  return best;
}

void Reliable::mark_sent(int slot, uint64_t now_ms) {
  Out& o = out_[slot];
  if (o.sent) {
    ++retransmissions_;
    o.timeout_ms = o.timeout_ms >= kMaxTimeoutMs / 2 ? kMaxTimeoutMs : o.timeout_ms * 2;
  }
  o.sent = true;
  o.next_ms = now_ms + o.timeout_ms;
}

uint64_t Reliable::next_due() const {
  uint64_t next = ~0ull;
  for (const Out& o : out_)
    if (o.used && o.next_ms < next) next = o.next_ms;
  return next;
}

uint32_t Reliable::take_acks(uint32_t* ids, uint32_t max) {
  const uint32_t n = ack_count_ < max ? ack_count_ : max;
  for (uint32_t i = 0; i < n; ++i) ids[i] = acks_[i];
  for (uint32_t i = n; i < ack_count_; ++i) acks_[i - n] = acks_[i];
  ack_count_ -= n;
  return n;
}

// ------------------------------------------------------------------------------------------------ key method 2

namespace {
// OpenVPN's write_string: a u16 length counting the NUL, the text, the NUL.
bool put_string(ByteBuffer* out, StringView s) {
  if (s.size() > 0xFFFE) [[unlikely]] return false;
  const uint32_t n = static_cast<uint32_t>(s.size()) + 1;
  const uint8_t length[2] = {static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
  return out->append(ConstByteView(length)) && out->append(s.bytes()) && out->put8(0);
}
bool put_empty_string(ByteBuffer* out) { return out->put8(0) && out->put8(0); }

// A string as read_string takes it: 0 more bytes needed, -1 malformed, else the bytes it took (`text` without the NUL).
int64_t take_string(ConstByteView data, uint64_t at, StringView* text) {
  if (data.size() < at + 2) return 0;
  const uint32_t n = static_cast<uint32_t>(data[at]) << 8 | data[at + 1];
  if (data.size() - at - 2 < n) return 0;
  if (n == 0) {
    *text = StringView();
    return 2;
  }
  const ConstByteView body = data.subview(at + 2, n);
  if (body[n - 1] != 0) [[unlikely]] return -1;
  *text = StringView(body.first(n - 1));
  return 2 + static_cast<int64_t>(n);
}
}  // namespace

bool build_key_method_2(const KeyMethodClient& source, StringView options, bool send_credentials, StringView user, StringView password, StringView peer_info,
                        ByteBuffer* out) {
  bool ok = out->put_zeros(4) && out->put8(2) && out->append(ConstByteView(source.pre_master)) && out->append(ConstByteView(source.random1)) &&
            out->append(ConstByteView(source.random2)) && put_string(out, options);
  if (send_credentials) ok = ok && put_string(out, user) && put_string(out, password);
  else ok = ok && put_empty_string(out) && put_empty_string(out);
  return ok && put_string(out, peer_info);
}

int64_t parse_server_key_method_2(ConstByteView data, uint8_t random1[32], uint8_t random2[32], String* options) {
  if (data.size() < 5) return 0;
  if (data[0] | data[1] | data[2] | data[3]) [[unlikely]] return -1;
  if (data[4] != 2) [[unlikely]] return -1;   // key method 1 (static keys over TLS) went with OpenVPN 2.5
  if (data.size() < 5 + 64) return 0;
  uint64_t at = 5 + 64;
  // options, then the user name and password (empty from a server) and the peer info
  StringView option_text;
  for (int i = 0; i < 4; ++i) {
    StringView s;
    const int64_t n = take_string(data, at, &s);
    if (n <= 0) return n;
    if (i == 0) option_text = s;
    at += static_cast<uint64_t>(n);
  }
  for (uint32_t i = 0; i < 32; ++i) {
    random1[i] = data[5 + i];
    random2[i] = data[5 + 32 + i];
  }
  if (options && !options->assign(option_text)) [[unlikely]] return -1;
  return static_cast<int64_t>(at);
}

void derive_key2_prf(const KeyMethodClient& client, const uint8_t server_random1[32], const uint8_t server_random2[32], const uint8_t client_sid[8],
                     const uint8_t server_sid[8], Key2* out) {
  uint8_t master[48];
  openvpn_prf(ConstByteView(client.pre_master), "OpenVPN master secret", ConstByteView(client.random1), ConstByteView(server_random1, 32), ConstByteView(),
              ConstByteView(), ByteView(master));
  openvpn_prf(ConstByteView(master), "OpenVPN key expansion", ConstByteView(client.random2), ConstByteView(server_random2, 32), ConstByteView(client_sid, 8),
              ConstByteView(server_sid, 8), ByteView(out->bytes));
  ByteView(master).fill(0);
}

// ------------------------------------------------------------------------------------------------ compression framing

namespace {
constexpr uint8_t kLzoCompressed = 0x66, kNoCompress = 0xFA, kLz4Compressed = 0x69, kNoCompressSwap = 0xFB;
constexpr uint8_t kV2Indicator = 0x50, kV2Uncompressed = 0, kV2Lz4 = 1, kV2Lzo = 2;
}  // namespace

bool frame_outgoing(CompressFraming mode, ConstByteView packet, ByteBuffer* out) {
  out->clear();
  switch (mode) {
    case CompressFraming::None: return out->append(packet);
    case CompressFraming::LzoV1: return out->put8(kNoCompress) && out->append(packet);
    case CompressFraming::SwapV1:
      if (packet.empty()) return out->put8(kNoCompressSwap);
      return out->put8(kNoCompressSwap) && out->append(packet.subview(1)) && out->put8(packet[0]);
    case CompressFraming::V2:
      if (!packet.empty() && packet[0] == kV2Indicator) return out->put8(kV2Indicator) && out->put8(kV2Uncompressed) && out->append(packet);
      return out->append(packet);
  }
  return false;
}

bool unframe_incoming(CompressFraming mode, ConstByteView payload, ByteBuffer* out, uint32_t max_size) {
  out->clear();
  if (payload.empty()) return true;
  switch (mode) {
    case CompressFraming::None: return out->append(payload);
    case CompressFraming::LzoV1:
      if (payload[0] == kNoCompress) return out->append(payload.subview(1));
      if (payload[0] == kLzoCompressed) return media::lzo1x_decompress(payload.subview(1), out, max_size);
      // (a peer with "compress lz4" framing where "comp-lzo" was expected: not this framing)
      return false;
    case CompressFraming::SwapV1: {
      const uint8_t head = payload[0];
      if (head != kNoCompressSwap && head != kLz4Compressed && head != kLzoCompressed && head != kNoCompress) [[unlikely]] return false;
      if (head == kNoCompress) return out->append(payload.subview(1));                  // (LZO framing: never swapped)
      if (head == kLzoCompressed) return media::lzo1x_decompress(payload.subview(1), out, max_size);
      // the byte that was moved to the end goes back to the front
      ByteBuffer& unswapped = *out;
      if (payload.size() < 2) return true;   // only the header: an empty packet
      if (head == kNoCompressSwap) return unswapped.put8(payload[payload.size() - 1]) && unswapped.append(payload.subview(1, payload.size() - 2));
      // LZ4: un-swap into a scratch copy, then decompress
      uint8_t scratch[4096];
      if (payload.size() - 1 > sizeof scratch) [[unlikely]] return false;
      scratch[0] = payload[payload.size() - 1];
      ByteView(scratch).subview(1, payload.size() - 2).copy_from(payload.subview(1, payload.size() - 2));
      return media::lz4_block_decompress(ConstByteView(scratch, payload.size() - 1), out, max_size);
    }
    case CompressFraming::V2:
      if (payload[0] != kV2Indicator) return out->append(payload);
      if (payload.size() < 2) [[unlikely]] return false;
      if (payload[1] == kV2Uncompressed) return out->append(payload.subview(2));
      if (payload[1] == kV2Lz4) return media::lz4_block_decompress(payload.subview(2), out, max_size);
      if (payload[1] == kV2Lzo) return media::lzo1x_decompress(payload.subview(2), out, max_size);
      return false;   // Snappy (3) and anything else: never offered
  }
  return false;
}

bool append_base64(ConstByteView data, String* out) {
  static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (uint64_t i = 0; i < data.size(); i += 3) {
    const uint64_t left = data.size() - i;
    const uint32_t v = static_cast<uint32_t>(data[i]) << 16 | (left > 1 ? static_cast<uint32_t>(data[i + 1]) << 8 : 0) | (left > 2 ? data[i + 2] : 0);
    const char quad[4] = {kAlphabet[v >> 18], kAlphabet[(v >> 12) & 63], left > 1 ? kAlphabet[(v >> 6) & 63] : '=', left > 2 ? kAlphabet[v & 63] : '='};
    if (!out->append(StringView(quad, 4))) [[unlikely]] return false;
  }
  return true;
}

}  // namespace network::vpn::openvpn
