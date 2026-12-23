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
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaBackdoor.hpp"

namespace hardware::vmw_svga {

const char* rpc_status_name(RpcStatus status) {
  switch (status) {
    case RpcStatus::Ok: return "ok";
    case RpcStatus::OpenFailed: return "no message channel";
    case RpcStatus::SendFailed: return "message not sent";
    case RpcStatus::ReceiveFailed: return "reply not received";
    case RpcStatus::TooLarge: return "reply too large";
  }
  return "?";
}

namespace {

constexpr uint32_t status_of(uint32_t word) { return word >> 16; }
constexpr uint32_t command_word(MessageCommand command) { return kBackdoorCommandMessage | (uint32_t{static_cast<uint16_t>(command)} << 16); }

}  // namespace

VmwSvgaRpc::VmwSvgaRpc(IVmwSvgaBackdoor& backdoor) : backdoor_(backdoor) {
  BackdoorCall c;
  c.bx = kRpciProtocol | kRpciCookieFlag;
  c.cx = command_word(MessageCommand::Open);
  backdoor_.low_bandwidth(c);
  if ((status_of(c.cx) & kMessageSuccess) == 0) [[unlikely]] return;
  open_ = true;
  channel_ = static_cast<uint16_t>(c.dx >> 16);
  cookie_high_ = c.si;
  cookie_low_ = c.di;
}

VmwSvgaRpc::~VmwSvgaRpc() { close(); }

BackdoorCall VmwSvgaRpc::call(MessageCommand command, uint32_t bx) {
  BackdoorCall c;
  c.bx = bx;
  c.cx = command_word(command);
  c.dx = uint32_t{channel_} << 16;
  c.si = cookie_high_;
  c.di = cookie_low_;
  backdoor_.low_bandwidth(c);
  return c;
}

void VmwSvgaRpc::close() {
  if (!open_) return;
  (void)call(MessageCommand::Close, 0);
  open_ = false;
}

bool VmwSvgaRpc::send_once(ConstByteView message, bool* retry) {
  *retry = false;
  const BackdoorCall size = call(MessageCommand::SendSize, static_cast<uint32_t>(message.size()));
  const uint32_t size_status = status_of(size.cx);
  if ((size_status & kMessageSuccess) == 0) [[unlikely]] {
    *retry = (size_status & kMessageCpt) != 0;
    return false;
  }
  if (message.empty()) return true;
  if ((size_status & kMessageHb) != 0 && backdoor_.high_bandwidth()) {
    const uint32_t hb = status_of(backdoor_.send_high(channel_, cookie_high_, cookie_low_, message));
    if ((hb & kMessageSuccess) == 0) [[unlikely]] {
      *retry = (hb & kMessageCpt) != 0;
      return false;
    }
    return true;
  }
  for (uint64_t at = 0; at < message.size(); at += 4) {
    uint32_t word = 0;
    const uint64_t piece = message.size() - at < 4 ? message.size() - at : 4;
    for (uint64_t i = 0; i < piece; ++i) word |= uint32_t{message[at + i]} << (8 * i);
    const uint32_t status = status_of(call(MessageCommand::SendPayload, word).cx);
    if ((status & kMessageSuccess) == 0) [[unlikely]] {
      *retry = (status & kMessageCpt) != 0;
      return false;
    }
  }
  return true;
}

RpcStatus VmwSvgaRpc::send(ConstByteView message) {
  if (!open_) [[unlikely]] return RpcStatus::OpenFailed;
  if (message.size() > 0xFFFFFFFFu) [[unlikely]] return RpcStatus::SendFailed;
  for (uint32_t attempt = 0; attempt <= kRpcRetries; ++attempt) {
    bool retry = false;
    if (send_once(message, &retry)) return RpcStatus::Ok;
    if (!retry) [[unlikely]] break;
  }
  return RpcStatus::SendFailed;
}

bool VmwSvgaRpc::receive_once(ByteView reply, uint32_t* length, bool* retry, bool* too_large) {
  *retry = false;
  *length = 0;
  const BackdoorCall size = call(MessageCommand::RecvSize, 0);
  const uint32_t size_status = status_of(size.cx);
  if ((size_status & kMessageSuccess) == 0) [[unlikely]] {
    *retry = (size_status & kMessageCpt) != 0;
    return false;
  }
  if ((size_status & kMessageDoRecv) == 0) return true;   // no reply
  const uint32_t bytes = size.bx;
  if (bytes > reply.size()) [[unlikely]] {
    *too_large = true;
    return false;
  }
  if (bytes != 0) {
    if ((size_status & kMessageHb) != 0 && backdoor_.high_bandwidth()) {
      const uint32_t hb = status_of(backdoor_.receive_high(channel_, cookie_high_, cookie_low_, reply.first(bytes)));
      if ((hb & kMessageSuccess) == 0) [[unlikely]] {
        *retry = (hb & kMessageCpt) != 0;
        return false;
      }
    } else {
      for (uint32_t at = 0; at < bytes; at += 4) {
        const BackdoorCall piece = call(MessageCommand::RecvPayload, kMessageSuccess);
        const uint32_t status = status_of(piece.cx);
        if ((status & kMessageSuccess) == 0) [[unlikely]] {
          *retry = (status & kMessageCpt) != 0;
          return false;
        }
        const uint32_t n = bytes - at < 4 ? bytes - at : 4;
        for (uint32_t i = 0; i < n; ++i) reply[at + i] = static_cast<uint8_t>(piece.bx >> (8 * i));
      }
    }
  }
  const uint32_t done = status_of(call(MessageCommand::RecvStatus, kMessageSuccess).cx);
  if ((done & kMessageSuccess) == 0) [[unlikely]] {
    *retry = (done & kMessageCpt) != 0;
    return false;
  }
  *length = bytes;
  return true;
}

RpcStatus VmwSvgaRpc::receive(ByteView reply, uint32_t* length) {
  *length = 0;
  if (!open_) [[unlikely]] return RpcStatus::OpenFailed;
  for (uint32_t attempt = 0; attempt <= kRpcRetries; ++attempt) {
    bool retry = false, too_large = false;
    if (receive_once(reply, length, &retry, &too_large)) return RpcStatus::Ok;
    if (too_large) [[unlikely]] return RpcStatus::TooLarge;
    if (!retry) [[unlikely]] break;
  }
  *length = 0;
  return RpcStatus::ReceiveFailed;
}

namespace {

// `prefix` + `text` into `out` (no allocation: the messages are short and bounded by the buffer).
uint32_t compose(ByteView out, StringView prefix, StringView text) {
  if (prefix.size() > out.size() || text.size() > out.size() - prefix.size()) [[unlikely]] return 0;
  for (uint64_t i = 0; i < prefix.size(); ++i) out[i] = static_cast<uint8_t>(prefix[i]);
  for (uint64_t i = 0; i < text.size(); ++i) out[prefix.size() + i] = static_cast<uint8_t>(text[i]);
  return static_cast<uint32_t>(prefix.size() + text.size());
}

constexpr uint64_t kMaxMessage = 512;

}  // namespace

bool vmw_host_log(IVmwSvgaBackdoor& backdoor, StringView text) {
  uint8_t buffer[kMaxMessage];
  const ByteView out(buffer, sizeof(buffer));
  const StringView clipped = text.size() > kMaxMessage - 4 ? text.substr(0, kMaxMessage - 4) : text;
  const uint32_t n = compose(out, StringView("log "), clipped);
  VmwSvgaRpc rpc(backdoor);
  if (!rpc.open()) [[unlikely]] return false;
  return rpc.send(ConstByteView(buffer, n)) == RpcStatus::Ok;
}

RpcStatus vmw_host_info_get(IVmwSvgaBackdoor& backdoor, StringView key, ByteView reply, uint32_t* length) {
  *length = 0;
  uint8_t buffer[kMaxMessage];
  const uint32_t n = compose(ByteView(buffer, sizeof(buffer)), StringView("info-get "), key);
  if (n == 0) [[unlikely]] return RpcStatus::SendFailed;
  VmwSvgaRpc rpc(backdoor);
  if (!rpc.open()) [[unlikely]] return RpcStatus::OpenFailed;
  const RpcStatus sent = rpc.send(ConstByteView(buffer, n));
  if (sent != RpcStatus::Ok) [[unlikely]] return sent;
  return rpc.receive(reply, length);
}

}  // namespace hardware::vmw_svga
