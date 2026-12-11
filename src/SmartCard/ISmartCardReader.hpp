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
// One smart-card reader (one slot of a reader device) as the resource manager (SmartCardManager.hpp) drives it: card presence and the
// count of insertions and removals, activation with the ATR, the protocol (PPS and the parameters), APDUs, reader controls, and what
// SCardGetAttrib reports about the reader.
//
// The manager calls one reader from one thread at a time (it holds the reader's I/O lock), except connected(), which any thread may ask.
#pragma once
#include "SmartCard/Atr.hpp"
#include "SmartCard/SmartCardTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace smartcard {

// What a reader is, for SCardGetAttrib (each SCARD_ATTR_* of the vendor, communication, protocol, power, security and mechanical classes).
struct ReaderInfo {
  char vendor[64] = {};               // SCARD_ATTR_VENDOR_NAME
  char ifd_type[64] = {};             // SCARD_ATTR_VENDOR_IFD_TYPE
  char serial[64] = {};               // SCARD_ATTR_VENDOR_IFD_SERIAL_NO (empty: the reader has none)
  uint32_t ifd_version = 0;           // SCARD_ATTR_VENDOR_IFD_VERSION (0xMMmmbbbb)
  uint32_t channel_id = 0;            // SCARD_ATTR_CHANNEL_ID (type << 16 | channel)
  uint32_t device_type = kReaderTypeUsb;
  uint32_t async_protocols = 0;       // SCARD_PROTOCOL_T0 / T1 bits
  uint32_t sync_protocols = 0;
  uint32_t default_clock_khz = 0, max_clock_khz = 0;
  uint32_t default_data_rate = 0, max_data_rate = 0;
  uint32_t max_ifsd = 0;
  uint32_t power_management = 0;      // 1: the reader powers the card down when it is idle
  uint32_t characteristics = 0;       // SCARD_ATTR_CHARACTERISTICS: 1 swallows, 2 ejects, 4 captures
  uint32_t user_auth_device = 0;      // 1: the reader has a PIN pad
  uint32_t voltages = 0;              // CCID bVoltageSupport bits (1: 5 V, 2: 3 V, 4: 1.8 V)
};

// The parameters the card runs at now (SCARD_ATTR_CURRENT_*).
struct CardParameters {
  uint32_t protocol = 0;              // kProtocolT0 / kProtocolT1, 0 before one was set
  uint8_t ta1 = 0x11;                 // Fi/Di in use
  uint8_t guard_time = 0;             // N
  uint8_t wi = 10;                    // T=0
  uint8_t bwi = 4, cwi = 13;          // T=1
  uint8_t ifsc = 32, ifsd = 32;       // T=1
  bool crc = false;                   // T=1 EDC
  uint32_t clock_khz = 0;
};

class ISmartCardReader {
 public:
  // The reader's name as the vendor gives it ("Vendor Product"); the manager makes it unique.
  virtual StringView name() const = 0;
  virtual const ReaderInfo& info() const = 0;
  // Whether the reader is still attached (any thread).
  virtual bool connected() const = 0;
  // Looks at the reader (its notifications, or its slot status): whether a card is in it now. Counts insertions and removals.
  virtual bool card_present() = 0;
  // Insertions and removals seen so far (a card swapped between two looks counts too).
  virtual uint32_t card_events() const = 0;
  // Activates the card (cold reset; with `warm`, after a deactivation if the reader has no warm reset of its own) and reads its ATR.
  // scard::kSuccess, kNoSmartcard, kUnresponsiveCard (no valid ATR), kReaderUnavailable.
  [[nodiscard]] virtual uint32_t power_on(bool warm, Atr* atr) = 0;
  [[nodiscard]] virtual uint32_t power_off() = 0;
  // Selects T=0 or T=1 for the activated card: PPS where the reader leaves it to the host, then the reader's parameters.
  [[nodiscard]] virtual uint32_t set_protocol(uint32_t protocol) = 0;
  virtual const CardParameters& parameters() const = 0;
  // One command APDU (short or extended) and the card's response with its status word. scard::kSuccess or the failure.
  [[nodiscard]] virtual uint32_t transmit(ConstByteView command, ByteBuffer* response) = 0;
  // Ejects the card where the reader can (scard::kSuccess), otherwise scard::kUnsupportedFeature.
  [[nodiscard]] virtual uint32_t eject() = 0;
  // Reader controls the manager does not answer itself (SCardControl): the PC/SC part 10 features of the reader. A code the reader does
  // not know: scard::kErrorInvalidFunction, as Windows answers.
  [[nodiscard]] virtual uint32_t control(uint32_t code, ConstByteView in, ByteBuffer* out) = 0;
  // SCARD_ATTR_SUPRESS_T1_IFS_REQUEST.
  virtual void set_suppress_ifs_request(bool suppress) = 0;

 protected:
  ~ISmartCardReader() = default;
};

}  // namespace smartcard
