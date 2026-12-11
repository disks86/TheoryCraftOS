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
// The block transmission protocol T=1 (ISO/IEC 7816-3:2006, section 11), for readers that leave it to the host (CCID "TPDU level"):
// blocks of NAD, PCB, LEN, up to 254 bytes of INF and an LRC or CRC; information blocks numbered N(S) 0/1 and chained with the M bit up
// to the card's IFSC; receive-ready blocks acknowledging a chained block or asking for one again; supervisory blocks: RESYNCH, IFS (the
// host's IFSD at the start, the card's IFSC at any time), ABORT and WTX (the waiting time extension, passed to the link for the next
// exchange).
//
// Error recovery follows 11.6.3: a block that is not valid (bad EDC or parity as the reader reports it, a length that does not agree, an
// unknown PCB, a sequence number out of turn) is answered with an R-block naming the error, a lost or garbled acknowledgement makes the
// host send its block again; after three failed attempts the host resynchronises (S(RESYNCH)), which starts the numbering over, and sends
// the command once more; a card that does not answer RESYNCH three times is lost (scard::kCommError: the caller resets it).
#pragma once
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace smartcard {

enum class LinkResult : uint8_t { Ok, BadBlock, Failed };

// Carries one T=1 block to the card and its answer back (CCID: one XfrBlock).
class IBlockLink {
 public:
  // Sends `block` and receives the answer into `reply` (*length bytes). `wtx`: the waiting time is multiplied by it for this exchange
  // (1 normally). BadBlock: the reader saw a parity error, an overrun or no answer in time (the block is not valid); Failed: the reader
  // or card is gone, stop.
  virtual LinkResult exchange(ConstByteView block, ByteView reply, uint32_t* length, uint8_t wtx) = 0;

 protected:
  ~IBlockLink() = default;
};

class T1Protocol {
 public:
  static constexpr uint32_t kMaxResponse = 65536 + 2;
  static constexpr uint32_t kMaxRetries = 3;

  // A fresh start after the ATR or PPS: N(S) = N(R) = 0, the card's IFSC and EDC from its ATR, `ifsd` the host's.
  void reset(uint8_t ifsc, uint8_t ifsd, bool crc);
  uint8_t ifsc() const { return ifsc_; }
  uint8_t ifsd() const { return ifsd_; }
  bool crc() const { return crc_; }
  // For a block the reader builds itself (CCID PC_to_RDR_Secure at TPDU level): the N(S) it is to carry, and the numbering after the
  // card answered it with an I-block.
  uint8_t send_sequence() const { return ns_; }
  void exchanged_by_reader() { ns_ ^= 1, nr_ ^= 1; }

  // Tells the card the host's IFSD (S(IFS request)); scard::kSuccess when the card agreed.
  [[nodiscard]] uint32_t negotiate_ifsd(IBlockLink& link);
  // One command APDU and its response (into *response, replacing it). scard::kSuccess, kCommError (the card is lost), kCommDataLost (the
  // card aborted the chain), kNoMemory, kInsufficientBuffer (a response over kMaxResponse).
  [[nodiscard]] uint32_t transceive(IBlockLink& link, ConstByteView command, ByteBuffer* response);

  // The block a sender would make (tests and the fake card use it too): `pcb`, `inf`, with the EDC. Its length, or 0 if `out` is short.
  static uint32_t make_block(uint8_t pcb, ConstByteView inf, bool crc, ByteView out);
  // The EDC of `bytes` into `out` (1 byte LRC or 2 bytes CRC, ISO/IEC 13239 as 7816-3 11.4.3 has it).
  static void edc(ConstByteView bytes, bool crc, uint8_t out[2]);

 private:
  enum class Kind : uint8_t { Invalid, I, R, S };
  struct Block {
    Kind kind = Kind::Invalid;
    uint8_t pcb = 0;
    ConstByteView inf;
    uint8_t error = 2;   // for Invalid: the R-block error code (1: EDC/parity, 2: other)
  };
  Block parse(ConstByteView block, LinkResult result) const;
  uint32_t build_i(ConstByteView command, uint64_t offset, ByteView out, bool* more) const;
  uint32_t resynchronise(IBlockLink& link);

  uint8_t ifsc_ = 32, ifsd_ = 32;
  bool crc_ = false;
  uint8_t ns_ = 0, nr_ = 0;
};

}  // namespace smartcard
