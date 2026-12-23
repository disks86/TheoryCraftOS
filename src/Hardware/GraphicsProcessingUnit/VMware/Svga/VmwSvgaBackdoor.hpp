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
// The VMware hypervisor backdoor and its message channel (RPC) (Svga.md 13.2), used for "log ..." messages to the host and "info-get ..." queries.
//
// IVmwSvgaBackdoor is the transport: a low-bandwidth (LB) call with the six 32-bit registers, and optional high-bandwidth (HB) byte transfers. The
// transport adds the magic (EAX 0x564D5868) and the low 16 bits of EDX (the port 0x5658, or the vmcall / vmmcall flags). VmwSvgaHostBackdoor
// (VmwSvgaBackdoorHost.cpp) is the CPU's: `in eax, dx` / vmcall / vmmcall and `rep outsb` / `rep insb` on x86-64, the I/O-emulation encoding in X7
// with `mrs xzr, mdccsr_el0` on arm64.
//
// VmwSvgaRpc runs the channel over any transport:
//   OPEN (EBX "RPCI" | 0x80000000: channel id in EDX[31:16], cookies in ESI (high) and EDI (low)),
//   SENDSIZE (EBX length; status HB 0x80 allows one HB transfer), the payload by HB or SENDPAYLOAD in 4-byte little-endian pieces, zero-padded,
//   RECVSIZE (status DORECV 0x2: a reply of EBX bytes), the reply by HB or RECVPAYLOAD (EBX SUCCESS, 4 bytes back in EBX each), RECVSTATUS,
//   CLOSE.
// Every call after OPEN carries EDX = channel << 16, ESI / EDI = the cookies, and succeeds when the status (ECX[31:16], EBX[31:16] for HB) has
// SUCCESS 0x1. A status with CPT 0x10 (a checkpoint interrupted the transfer) restarts from SENDSIZE or RECVSIZE, at most 3 times, as Linux does.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::vmw_svga {

inline constexpr uint32_t kBackdoorMagic = 0x564D5868;
inline constexpr uint16_t kBackdoorPort = 0x5658;
inline constexpr uint16_t kBackdoorHbPort = 0x5659;
inline constexpr uint16_t kBackdoorCommandMessage = 30;
inline constexpr uint32_t kRpciProtocol = 0x49435052;   // "RPCI"
inline constexpr uint32_t kRpciCookieFlag = 0x80000000u;

enum class MessageCommand : uint16_t { Open = 0, SendSize = 1, SendPayload = 2, RecvSize = 3, RecvPayload = 4, RecvStatus = 5, Close = 6 };
inline constexpr uint32_t kMessageSuccess = 0x1;
inline constexpr uint32_t kMessageDoRecv = 0x2;
inline constexpr uint32_t kMessageCpt = 0x10;
inline constexpr uint32_t kMessageHb = 0x80;

struct BackdoorCall {
  uint32_t bx = 0, cx = 0, dx = 0, si = 0, di = 0;   // in: EDX's low 16 bits are the transport's; out: what the host returned
  uint32_t ax = 0;                                     // out
};

class IVmwSvgaBackdoor {
 public:
  virtual void low_bandwidth(BackdoorCall& call) = 0;
  // False: HB transfers are not available on this transport (every byte then goes through LB calls).
  virtual bool high_bandwidth() const = 0;
  // An HB transfer for `channel` with the cookies; the status (EBX) the host returned.
  virtual uint32_t send_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ConstByteView data) = 0;
  virtual uint32_t receive_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ByteView data) = 0;

 protected:
  constexpr IVmwSvgaBackdoor() = default;
  ~IVmwSvgaBackdoor() = default;
};

enum class RpcStatus : uint8_t {
  Ok,
  OpenFailed,     // the host has no channel to give (the backdoor not answering, or out of channels)
  SendFailed,     // SENDSIZE or a payload piece lost SUCCESS (after the CPT retries)
  ReceiveFailed,  // RECVSIZE, a payload piece or RECVSTATUS lost SUCCESS (after the CPT retries)
  TooLarge,       // a reply longer than the buffer given (the reply is not read; the channel is closed)
};
const char* rpc_status_name(RpcStatus status);

// One message channel (open on construction, closed by close() or the destructor).
class VmwSvgaRpc {
 public:
  explicit VmwSvgaRpc(IVmwSvgaBackdoor& backdoor);
  ~VmwSvgaRpc();
  VmwSvgaRpc(const VmwSvgaRpc&) = delete;
  VmwSvgaRpc& operator=(const VmwSvgaRpc&) = delete;

  bool open() const { return open_; }
  uint16_t channel() const { return channel_; }
  [[nodiscard]] RpcStatus send(ConstByteView message);
  // The host's reply to the last message into `reply` (`*length` its byte count; 0 and Ok when there is none).
  [[nodiscard]] RpcStatus receive(ByteView reply, uint32_t* length);
  void close();

 private:
  BackdoorCall call(MessageCommand command, uint32_t bx);
  bool send_once(ConstByteView message, bool* retry);
  bool receive_once(ByteView reply, uint32_t* length, bool* retry, bool* too_large);
  IVmwSvgaBackdoor& backdoor_;
  bool open_ = false;
  uint16_t channel_ = 0;
  uint32_t cookie_high_ = 0, cookie_low_ = 0;
};

inline constexpr uint32_t kRpcRetries = 3;

// "log <text>": one message on a new channel (as Linux does), the reply not read. False if it could not be delivered.
[[nodiscard]] bool vmw_host_log(IVmwSvgaBackdoor& backdoor, StringView text);
// "info-get <key>": the host's reply ("1 <value>" on success, "0 ..." otherwise, as the host formats it) into `reply`.
[[nodiscard]] RpcStatus vmw_host_info_get(IVmwSvgaBackdoor& backdoor, StringView key, ByteView reply, uint32_t* length);

enum class BackdoorMethod : uint8_t { None, Port, Vmcall, Vmmcall };

// The CPU's backdoor. detect() decides it once: on x86-64 the CPUID hypervisor leaf must name "VMwareVMware" (an Intel TDX guest is refused: the
// TDG.VP.VMCALL path is an open gap), and leaf 0x40000010 ECX bit 1 / bit 0 selects vmcall / vmmcall over the port; on arm64 the backdoor is taken
// as present (an SVGA device implies a VMware host; there is no CPUID). HB transfers use the I/O port on x86-64 and the REP encodings on arm64.
class VmwSvgaHostBackdoor final : public IVmwSvgaBackdoor {
 public:
  VmwSvgaHostBackdoor() = default;
  [[nodiscard]] static BackdoorMethod detect();
  // A transport for `method` (None: every call fails as if no host answered).
  explicit VmwSvgaHostBackdoor(BackdoorMethod method) : method_(method) {}
  BackdoorMethod method() const { return method_; }

  void low_bandwidth(BackdoorCall& call) override;
  bool high_bandwidth() const override { return method_ != BackdoorMethod::None; }
  uint32_t send_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ConstByteView data) override;
  uint32_t receive_high(uint16_t channel, uint32_t cookie_high, uint32_t cookie_low, ByteView data) override;

 private:
  BackdoorMethod method_ = BackdoorMethod::None;
};

}  // namespace hardware::vmw_svga
