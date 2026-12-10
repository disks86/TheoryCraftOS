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

// The OpenVPN 2.x wire protocol below the TLS session: the opcodes, the control packet layout (acknowledgements, message packet ids), the
// reliability layer that carries the TLS byte stream over an unreliable transport, the key method 2 messages, the data channel's
// compression framing, and the in-band ping and OCC messages.
//
// A control packet, after the tls-auth / tls-crypt wrapping is taken off:
//   [opcode << 3 | key_id] [session id: 8] [ack count: 1] [acked ids: 4 each] [remote session id: 8, if acks] [message id: 4, not in P_ACK_V1]
//   [payload: a piece of the TLS stream]
#pragma once
#include "Network/Vpn/OpenVpn/OpenVpnCrypto.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnPush.hpp"
#include "Utility/String.hpp"

namespace network::vpn::openvpn {

enum Opcode : uint8_t {
  kControlSoftResetV1 = 3,
  kControlV1 = 4,
  kAckV1 = 5,
  kDataV1 = 6,
  kControlHardResetClientV2 = 7,
  kControlHardResetServerV2 = 8,
  kDataV2 = 9,
  kControlHardResetClientV3 = 10,
  kControlWkcV1 = 11,
};
constexpr uint8_t opcode_byte(uint8_t opcode, uint8_t key_id) { return static_cast<uint8_t>(opcode << 3 | (key_id & 7)); }

// The IV_PROTO bits a client announces in its peer info.
enum IvProto : uint32_t {
  kIvProtoDataV2 = 1u << 1,
  kIvProtoRequestPush = 1u << 2,
  kIvProtoTlsKeyExport = 1u << 3,
  kIvProtoAuthPendingKw = 1u << 4,
  kIvProtoNcpP2p = 1u << 5,
  kIvProtoDnsOption = 1u << 6,
  kIvProtoCcExitNotify = 1u << 7,
  kIvProtoAuthFailTemp = 1u << 8,
  kIvProtoDynTlsCrypt = 1u << 9,
};

// The in-band messages of the data channel.
constexpr uint8_t kPingMessage[16] = {0x2a, 0x18, 0x7b, 0xf3, 0x64, 0x1e, 0xb4, 0xcb, 0x07, 0xed, 0x2d, 0x0a, 0x98, 0x1f, 0xc7, 0x48};
constexpr uint8_t kOccMagic[16] = {0x28, 0x7f, 0x34, 0x6b, 0xd4, 0xef, 0x7a, 0x81, 0x2d, 0x56, 0xb8, 0xd3, 0xaf, 0xc5, 0x45, 0x9c};
enum OccOpcode : uint8_t { kOccRequest = 0, kOccReply = 1, kOccMtuLoadRequest = 2, kOccMtuLoad = 3, kOccMtuRequest = 4, kOccMtuReply = 5, kOccExit = 6 };

constexpr uint32_t kMaxAcksPiggyback = 4, kMaxAcksInAck = 8;

// One control packet, parsed (views into the packet it was read from).
struct ControlPacket {
  uint8_t opcode = 0, key_id = 0;
  uint8_t session[kSessionIdBytes] = {};
  uint32_t acks[kMaxAcksInAck] = {};
  uint32_t ack_count = 0;
  uint8_t remote_session[kSessionIdBytes] = {};   // whose packets the acks are for (when ack_count > 0)
  bool has_message_id = false;
  uint32_t message_id = 0;
  ConstByteView payload;
};
// Reads the part after the opcode and session id (`rest`, from ControlWrap::unwrap). False if malformed.
[[nodiscard]] bool parse_control(uint8_t op_byte, const uint8_t session[kSessionIdBytes], ConstByteView rest, ControlPacket* out);
// Writes the part after the opcode and session id: the acks (with `remote_session` when there are any), then the message id and the
// payload unless the opcode is P_ACK_V1.
[[nodiscard]] bool build_control_rest(uint8_t opcode, const uint32_t* acks, uint32_t ack_count, ConstByteView remote_session, uint32_t message_id,
                                      ConstByteView payload, ByteBuffer* out);

// OpenVPN's reliability layer for one key state's control channel (reliable.c): numbered messages, sent with a window and retransmitted
// with a doubling timeout until acknowledged; received messages are acknowledged (again, if seen before) and handed on in order.
class Reliable {
 public:
  static constexpr uint32_t kSendWindow = 6, kReceiveWindow = 12, kInitialTimeoutMs = 2000, kMaxTimeoutMs = 128000, kMaxPendingAcks = 16;
  static constexpr uint32_t kMaxPayload = 1400;   // a control message's payload, at most

  Reliable() = default;
  // Room for another message to send.
  bool can_send() const;
  // Queues a message (opcode and payload of at most kMaxPayload bytes) under the next message id. False if the window is full or the
  // payload too long.
  [[nodiscard]] bool send(uint8_t opcode, ConstByteView payload, uint64_t now_ms);
  // The peer acknowledged `id`.
  void acknowledged(uint32_t id);
  // Nothing sent is waiting for an acknowledgement.
  bool all_acknowledged() const;
  // A message the peer sent. False if it is outside the window (dropped, not acknowledged); true otherwise (it is acknowledged, and kept
  // unless it was seen before).
  [[nodiscard]] bool received(uint32_t id, uint8_t opcode, ConstByteView payload);
  // The next message in order, if it has come: its opcode and payload.
  bool next_in_order(uint8_t* opcode, ByteBuffer* payload);   // (false if memory ran out too)
  // The message (index into the send window) due to be sent or resent at `now_ms`, or -1. mark_sent() after it went out.
  int due(uint64_t now_ms) const;
  uint8_t message_opcode(int slot) const { return out_[slot].opcode; }
  uint32_t message_id(int slot) const { return out_[slot].id; }
  ConstByteView message_payload(int slot) const { return ConstByteView(out_[slot].payload, out_[slot].length); }
  void mark_sent(int slot, uint64_t now_ms);
  // When the next resend is due (UINT64_MAX: none).
  uint64_t next_due() const;
  // Acknowledgements waiting to be sent: up to `max` are taken into `ids`.
  uint32_t take_acks(uint32_t* ids, uint32_t max);
  uint32_t pending_acks() const { return ack_count_; }
  // Acknowledgements taken that could not be sent: they wait again.
  void restore_acks(const uint32_t* ids, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) add_ack(ids[i]);
  }
  // Messages resent (for the log).
  uint32_t retransmissions() const { return retransmissions_; }

 private:
  struct Out {
    bool used = false, sent = false;
    uint8_t opcode = 0;
    uint32_t id = 0, timeout_ms = kInitialTimeoutMs, length = 0;
    uint64_t next_ms = 0;
    uint8_t payload[kMaxPayload];
  };
  struct In {
    bool used = false;
    uint8_t opcode = 0;
    uint32_t id = 0, length = 0;
    uint8_t payload[kMaxPayload];
  };
  void add_ack(uint32_t id);
  Out out_[kSendWindow];
  In in_[kReceiveWindow];
  uint32_t next_send_id_ = 0, next_receive_id_ = 0;
  uint32_t acks_[kMaxPendingAcks] = {};
  uint32_t ack_count_ = 0;
  uint32_t retransmissions_ = 0;
};

// What a client writes in key method 2 (after the TLS handshake, as TLS application data).
struct KeyMethodClient {
  uint8_t pre_master[48] = {};
  uint8_t random1[32] = {}, random2[32] = {};
  ~KeyMethodClient() {
    ByteView(pre_master).fill(0);
    ByteView(random1).fill(0);
    ByteView(random2).fill(0);
  }
};
// Builds the client's key method 2 message: 0 (u32), 2, the key source, then the options string, the user name and password (two empty
// strings when `send_credentials` is false), and the peer info.
[[nodiscard]] bool build_key_method_2(const KeyMethodClient& source, StringView options, bool send_credentials, StringView user, StringView password,
                                      StringView peer_info, ByteBuffer* out);
// The server's key method 2 message at the start of `data`: its randoms, its options string (into `options`, may be null), and how many
// bytes it took. 0 if more bytes are needed; -1 if it is malformed.
int64_t parse_server_key_method_2(ConstByteView data, uint8_t random1[32], uint8_t random2[32], String* options);

// The data channel's key block from key method 2's sources (the PRF way, for servers without key-derivation tls-ekm).
void derive_key2_prf(const KeyMethodClient& client, const uint8_t server_random1[32], const uint8_t server_random2[32], const uint8_t client_sid[8],
                     const uint8_t server_sid[8], Key2* out);

// Compression framing of a data channel payload (the payload already decrypted or still to be encrypted).
// Adds the framing for `mode` around `packet` (never compressing: the stub framings; Compressor in OpenVpnCompression.hpp compresses) into
// `out`.
[[nodiscard]] bool frame_outgoing(CompressFraming mode, ConstByteView packet, ByteBuffer* out);
// Takes the framing off (and decompresses LZ4 or LZO if the peer compressed) into `out`. False if the framing is not valid for `mode` or
// the compressed data is corrupt.
[[nodiscard]] bool unframe_incoming(CompressFraming mode, ConstByteView payload, ByteBuffer* out, uint32_t max_size);

// Standard base64 of `data`, appended to `out`.
[[nodiscard]] bool append_base64(ConstByteView data, String* out);

}  // namespace network::vpn::openvpn
