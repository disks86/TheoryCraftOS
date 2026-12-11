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
// Smart-card redirection (MS-RDPESC) over device redirection (rdpdr): this computer's smart-card readers, as its resource manager
// (smartcard::SmartCardManager) has them, offered to the remote computer as the device "SCARD" (RDPDR_DTYP_SMARTCARD). The remote computer's
// winscard sends each SCard* call as an IRP_MJ_DEVICE_CONTROL with an SCARD_IOCTL_* code; its input is the call's structure encoded with the
// RPC type serialization (MS-RPCE 2.2.6: the common and private headers, then NDR), and the answer is the return structure encoded the same way.
//
// Every SCARD_IOCTL_* of MS-RDPESC 2.2.2 is answered, ANSI and Unicode: contexts, reader groups and readers (list, introduce, forget, groups),
// LocateCards (by name and by ATR), GetStatusChange, Cancel, Connect/Reconnect/Disconnect, Begin/EndTransaction, State, Status, Transmit (with
// the PCI), Control, Get/SetAttrib, the card cache, GetTransmitCount, GetReaderIcon, GetDeviceTypeId and the started event. Decoding checks every
// count, pointer, string and range against the bytes there are (and against the IDL's [range]s); a call that does not decode gets
// STATUS_INVALID_PARAMETER and no answer structure.
//
// Calls that wait (GetStatusChange with a time-out, BeginTransaction while another handle holds the card) never block the channel: they are kept
// and looked at again on each poll() until they can be answered, they time out, or Cancel/ReleaseContext ends them (SCARD_E_CANCELLED). The
// remote computer reaches only the contexts it established and the cards connected through them; the channel going away releases them all.
// Card I/O (Transmit, Control) runs on the channel's thread: a card answers in milliseconds, a long signature in well under a second.
#pragma once
#include "Network/RemoteDesktop/Rdp/RdpDrive.hpp"
#include "ObjectContainer/List.hpp"
#include "SmartCard/SmartCardManager.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::remote::rdp {

namespace scard_ioctl {
constexpr uint32_t code(uint32_t function) { return 0x00090000u | (function << 2); }
constexpr uint32_t kEstablishContext = code(5), kReleaseContext = code(6), kIsValidContext = code(7), kListReaderGroupsA = code(8),
                   kListReaderGroupsW = code(9), kListReadersA = code(10), kListReadersW = code(11), kIntroduceReaderGroupA = code(20),
                   kIntroduceReaderGroupW = code(21), kForgetReaderGroupA = code(22), kForgetReaderGroupW = code(23), kIntroduceReaderA = code(24),
                   kIntroduceReaderW = code(25), kForgetReaderA = code(26), kForgetReaderW = code(27), kAddReaderToGroupA = code(28),
                   kAddReaderToGroupW = code(29), kRemoveReaderFromGroupA = code(30), kRemoveReaderFromGroupW = code(31), kLocateCardsA = code(38),
                   kLocateCardsW = code(39), kGetStatusChangeA = code(40), kGetStatusChangeW = code(41), kCancel = code(42), kConnectA = code(43),
                   kConnectW = code(44), kReconnect = code(45), kDisconnect = code(46), kBeginTransaction = code(47), kEndTransaction = code(48),
                   kState = code(49), kStatusA = code(50), kStatusW = code(51), kTransmit = code(52), kControl = code(53), kGetAttrib = code(54),
                   kSetAttrib = code(55), kAccessStartedEvent = code(56), kReleaseStartedEvent = code(57), kLocateCardsByAtrA = code(58),
                   kLocateCardsByAtrW = code(59), kReadCacheA = code(60), kReadCacheW = code(61), kWriteCacheA = code(62), kWriteCacheW = code(63),
                   kGetTransmitCount = code(64), kGetReaderIcon = code(65), kGetDeviceTypeId = code(66);
}  // namespace scard_ioctl

class RdpSmartCard {
 public:
  static constexpr uint32_t kDeviceType = 0x00000020;    // RDPDR_DTYP_SMARTCARD
  static constexpr uint32_t kMaxContexts = 256;
  static constexpr uint32_t kMaxWaits = 64;
  static constexpr uint32_t kMaxReaderStates = 11;      // (GetStatusChange_Call: [range(0, 11)])
  static constexpr uint32_t kMaxBuffer = 66560;         // Transmit and Control
  static constexpr uint32_t kMaxMultiString = 65536;
  static constexpr uint32_t kMaxAtrMasks = 1000;
  static constexpr uint32_t kWaitPollMs = 50;
  static constexpr uint32_t kAutoAllocate = 0xFFFFFFFF;   // SCARD_AUTOALLOCATE as a buffer length

  RdpSmartCard(allocators::IAllocator& allocator, smartcard::SmartCardManager& manager, uint32_t device_id, IIoCompletions& completions);
  ~RdpSmartCard();
  RdpSmartCard(const RdpSmartCard&) = delete;
  RdpSmartCard& operator=(const RdpSmartCard&) = delete;

  uint32_t device_id() const { return device_id_; }
  // One request for the device. False if the session failed.
  bool handle(const DeviceIoRequest& request);
  // Answers the waiting calls that can be answered now. False if the session failed.
  bool poll(uint64_t now_ms);
  // Calls are waiting (poll() has work every kWaitPollMs).
  bool waiting() const { return waits_.count() > 0; }
  // The channel is going: every context is released, waiting calls are not answered.
  void close_all();

  // For the tests.
  uint32_t context_count() const { return static_cast<uint32_t>(contexts_.count()); }
  uint32_t wait_count() const { return static_cast<uint32_t>(waits_.count()); }

 private:
  struct Call;
  struct Wait;

  bool device_control(const DeviceIoRequest& request);
  // The answer to one call: `ndr` (the return structure) wrapped in the type serialization headers, in a DR_CONTROL_RSP.
  bool answer(uint32_t completion_id, uint32_t output_limit, ConstByteView ndr);
  bool answer_status(uint32_t completion_id, uint32_t status);
  bool answer_long(uint32_t completion_id, uint32_t output_limit, uint32_t code);
  bool dispatch(Call& call);
  bool owns_context(uint32_t context) const;
  bool owns_card(uint32_t card) const;
  bool finish_wait(Wait& wait, uint32_t code);
  bool end_waits(uint32_t context, uint32_t card, uint32_t code);

  allocators::IAllocator& allocator_;
  smartcard::SmartCardManager& manager_;
  uint32_t device_id_;
  IIoCompletions& completions_;
  List<uint32_t> contexts_;
  List<UniquePointer<Wait>> waits_;
};

}  // namespace network::remote::rdp
