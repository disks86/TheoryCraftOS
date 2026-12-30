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

// The DisplayPort AUX channel of an R600/R700 (docs/Hardware/AMD/R600R700.md 12; RadeonKmsCore.md 12.12 "AUX through ATOM"). DCE2 and
// DCE3 have no native AUX engine: every AUX message is one run of the ATOM command table ProcessAuxChannelTransaction (78).
//
// - IAmdR600AuxTransport is one run of that table. AmdR600AtomAuxTransport runs it on the card's interpreter through the AtomBios unit's
//   amd_atom::aux_transaction (AtomBios.md 12.6: the request header and payload at scratch byte 4, the argument block, the reply status
//   and length the table writes back, the reply bytes from scratch byte 20, all under one interpreter session so that the copy-in, the run
//   and the copy-out are not interleaved with another table). It is reused, not rewritten.
// - AmdR600DpAux turns one AUX message of RadeonKmsCore's AmdRadeonDpAux into a transaction (address, request code, payload or read size)
//   and decodes the reply status (1 timeout, 2 and 3 I/O errors, else the AUX reply code in bits 7:4). The retries, DPCD access and I2C
//   over AUX are RadeonKmsCore's AmdRadeonDpAux (reused, not copied). A write carries at most 12 payload bytes (the transmit-size nibble
//   of the header is 4 bits, header included), a read at most 16.
//
// The hot-plug id of the argument block is amd_radeon::atom_aux_hpd(): 0 on every chip of this unit (it is a DCE4 field).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDp.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

// 12.12 / AtomBios.md 12.6: the table and the reply status values that are not an AUX reply.
namespace aux {
inline constexpr uint32_t kTable = amd_atom::command::kProcessAuxChannelTransaction;
inline constexpr uint32_t kMaxRequest = amd_atom::kAuxMaxPayload;   // payload bytes of one transaction
inline constexpr uint8_t kStatusTimeout = 1, kStatusFlags = 2, kStatusError = 3;
}  // namespace aux

struct AmdR600AuxReply {
  uint8_t status = 0;   // ucReplyStatus
  uint8_t length = 0;   // ucDataOutLen: the reply's data bytes
};

// One run of ProcessAuxChannelTransaction.
class IAmdR600AuxTransport {
 public:
  // Runs `transaction`; on return min(reply->length, reply_data.size()) reply bytes are in `reply_data`. False when the table did not
  // run (missing, interpreter error, a scratch too small, or a transaction amd_atom::aux_transaction refuses: an oversized payload, an
  // address above 20 bits).
  [[nodiscard]] virtual bool transact(const amd_atom::AtomAuxTransaction& transaction, ByteView reply_data, AmdR600AuxReply* reply) = 0;

 protected:
  IAmdR600AuxTransport() = default;
  ~IAmdR600AuxTransport() = default;
};

// The transport on the card's interpreter. Both must outlive it.
class AmdR600AtomAuxTransport final : public IAmdR600AuxTransport {
 public:
  AmdR600AtomAuxTransport(amd_atom::AmdAtomInterpreter& interpreter, const amd_atom::AmdAtomImage& image)
      : interpreter_(interpreter), image_(image) {}
  bool transact(const amd_atom::AtomAuxTransaction& transaction, ByteView reply_data, AmdR600AuxReply* reply) override;
  // Whether the BIOS has the table (DisplayPort needs it).
  bool available() const { return image_.command_table(aux::kTable).present(); }
  uint32_t failures() const { return __atomic_load_n(&failures_, __ATOMIC_RELAXED); }

 private:
  amd_atom::AmdAtomInterpreter& interpreter_;
  const amd_atom::AmdAtomImage& image_;
  uint32_t failures_ = 0;   // atomic
};

// One connector's AUX channel over a transport.
class AmdR600DpAux final : public amd_radeon::AmdRadeonDpAux {
 public:
  static constexpr uint32_t kMaxRead = 16, kMaxWrite = 12;

  // `channel`: the connector's DDC line id (the AUX channel the table is told); `hpd`: amd_radeon::atom_aux_hpd() of its pin (0 on
  // every chip of this unit, which leaves the reserved byte 7 of the V1 argument block 0, as amd_atom::kAuxNoHpdId does).
  AmdR600DpAux(IAmdR600AuxTransport& transport, driver::ITimeSource& time, uint8_t channel, uint8_t hpd)
      : AmdRadeonDpAux(time, kMaxRead, kMaxWrite), transport_(transport), channel_(channel), hpd_(hpd) {}

  // One message in one run: the bytes moved (the payload size for an acknowledged write), or a negative AmdAux result.
  int32_t aux_transfer(Msg* msg) override;

 private:
  IAmdR600AuxTransport& transport_;
  uint8_t channel_;
  uint8_t hpd_;
};

}  // namespace hardware::amd_r600
