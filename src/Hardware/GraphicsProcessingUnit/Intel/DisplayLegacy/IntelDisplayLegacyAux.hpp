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

// The DisplayPort AUX channel of the legacy display (docs/Hardware/Intel/DisplayLegacy.md section 12.7 "AUX channel"): the channel
// registers of each platform, the bit clock dividers (with the Lynx Point H second divider), the transaction of the document (busy
// wait, five attempts per divider, the error retries, the received size), the AUX message format of the DisplayPort specification
// (request, 20-bit address, length; reply codes), the DPCD reads and writes the link code uses (IDpcdAux), and I2C over AUX for the
// EDID (II2cBus, read with i2c_edid).
//
// One transaction at a time per channel (a kernel::Mutex); calls wait, so never from the interrupt routine. On eDP the panel needs VDD
// for AUX: with a panel power sequencer given, VDD is forced on before the first transaction and left on (the caller drops it with
// IntelDisplayLegacyPps::vdd_disable when its AUX work is done).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPps.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_display_legacy {

enum class AuxStatus : uint8_t {
  Ok,
  Busy,            // the channel stayed busy before the request, or no attempt completed
  Timeout,         // the sink did not answer (TIME_OUT_ERROR on the last attempt)
  ReceiveError,    // the reply was corrupt (RECEIVE_ERROR on the last attempt)
  Protocol,        // a received size of 0 or above 20, or a reply too short for the request
  Nack,            // the sink refused (native or I2C NACK)
  Defer,           // the sink kept deferring for every retry
  InvalidArgument, // a channel the platform does not have, or a message too long
  DeviceGone,      // the control register read all-ones
};

namespace aux {
inline constexpr uint32_t kMaxBytes = 20;            // a transaction moves at most 20 bytes each way (five data registers)
inline constexpr uint32_t kMaxPayload = 16;          // DisplayPort AUX: 16 data bytes per request
inline constexpr uint32_t kHeaderBytes = 4, kBareAddressBytes = 3;
inline constexpr uint32_t kAttempts = 5;
inline constexpr uint32_t kBusyReads = 3;
inline constexpr uint64_t kBusyReadIntervalUs = 1000;
inline constexpr uint64_t kDoneTimeoutUs = 10000;
inline constexpr uint64_t kDonePollUs = 10;
inline constexpr uint64_t kReceiveErrorDelayUs = 500;
inline constexpr uint32_t kPrecharge = 3;             // 6 us: (32 - 10 - 16) / 2
inline constexpr uint32_t kReplyTries = 32;           // DEFER / transport retries of one message
inline constexpr uint64_t kDeferDelayUs = 500;

// Request codes (high nibble of the first byte) and reply codes (high nibble of the reply byte).
inline constexpr uint8_t kI2cWrite = 0x0, kI2cRead = 0x1, kI2cWriteStatusUpdate = 0x2, kI2cMot = 0x4, kNativeWrite = 0x8, kNativeRead = 0x9;
inline constexpr uint8_t kNativeReplyMask = 0x3, kNativeAck = 0x0, kNativeNack = 0x1, kNativeDefer = 0x2;
inline constexpr uint8_t kI2cReplyMask = 0xC, kI2cAck = 0x0, kI2cNack = 0x4, kI2cDefer = 0x8;
}  // namespace aux

class IntelDisplayLegacyAux final : public II2cBus, public IDpcdAux {
 public:
  // `channel`: 0 A (the CPU eDP channel, Ironlake and later), 1 B, 2 C, 3 D. `rawclk_khz` and `cdclk_khz` feed the dividers (section 7.5,
  // 7.6). `edp_pps`: the panel power sequencer of an eDP port, or nullptr.
  IntelDisplayLegacyAux(const DisplayIo& io, uint8_t channel, uint32_t rawclk_khz, uint32_t cdclk_khz, IntelDisplayLegacyPps* edp_pps = nullptr);
  IntelDisplayLegacyAux(const IntelDisplayLegacyAux&) = delete;
  IntelDisplayLegacyAux& operator=(const IntelDisplayLegacyAux&) = delete;

  // Whether the platform has this channel (G4x B to D; Ironlake to Broadwell A to D; Valleyview B, C; Cherryview B to D).
  [[nodiscard]] bool exists() const { return exists_; }
  // The control register's address (0 when the channel does not exist).
  uint32_t control_address() const { return control_; }
  // The divider passes of section 12.7 (one, or two on Haswell/Broadwell with Lynx Point H for channels other than A).
  uint8_t divider_count() const { return divider_count_; }
  uint32_t divider(uint8_t pass) const { return pass < divider_count_ ? dividers_[pass] : 0; }
  // The control value that starts a transaction of `size` bytes at `divider`.
  [[nodiscard]] uint32_t control_value(uint32_t size, uint32_t divider) const;

  // One raw transaction: `send` (1 to 20 bytes) out, up to `receive.size()` bytes back; `*received` is the size the hardware reported
  // (at most receive.size() bytes are copied).
  [[nodiscard]] AuxStatus transact(ConstByteView send, ByteView receive, uint32_t* received);

  // One AUX message: `request` (aux::k*), a 20-bit address, the payload to write (writes) or the space to read into (reads, `read.size()`
  // is the length asked for). `*reply` receives the reply nibble, `*count` the data bytes read, or for an I2C write the bytes the sink
  // reported written when it sent the optional M byte (else the whole payload).
  [[nodiscard]] AuxStatus message(uint8_t request, uint32_t address, ConstByteView write, ByteView read, uint8_t* reply, uint32_t* count);

  // DPCD access in chunks of 16 bytes: DEFER and transport failures retried (32 times, 500 us apart), NACK fails at once.
  [[nodiscard]] AuxStatus dpcd_read_status(uint32_t address, ByteView out);
  [[nodiscard]] AuxStatus dpcd_write_status(uint32_t address, ConstByteView data);
  bool dpcd_read(uint32_t address, ByteView out) override { return dpcd_read_status(address, out) == AuxStatus::Ok; }
  bool dpcd_write(uint32_t address, ConstByteView data) override { return dpcd_write_status(address, data) == AuxStatus::Ok; }

  // I2C over AUX: each message opens with a bare address request with MOT ("middle of transaction"), moves its data in 16-byte requests
  // with MOT, and the transfer ends with a bare address request without MOT (also after a failure). Short reads continue where the sink
  // stopped; a partial I2C write is followed with WRITE_STATUS_UPDATE requests until the sink took every byte.
  [[nodiscard]] AuxStatus i2c_transfer(ArrayView<Message> messages);
  bool transfer(ArrayView<Message> messages) override { return i2c_transfer(messages) == AuxStatus::Ok; }
  // The sink's whole EDID (I2C over AUX at 0x50, with the segment pointer for blocks from 2 on), replacing *out.
  [[nodiscard]] bool read_edid(ByteBuffer* out) { return i2c_edid::read(*this, out); }

 private:
  AuxStatus transact_locked(ConstByteView send, ByteView receive, uint32_t* received);
  AuxStatus message_locked(uint8_t request, uint32_t address, ConstByteView write, ByteView read, uint8_t* reply, uint32_t* count);
  AuxStatus native_chunk(bool write, uint32_t address, ConstByteView data, ByteView out);
  AuxStatus i2c_chunk(uint8_t request, uint8_t i2c_address, ConstByteView write, ByteView read, uint32_t* moved);
  void ensure_vdd();

  DisplayIo io_;
  IntelDisplayLegacyPps* pps_;
  kernel::Mutex lock_;
  uint32_t control_ = 0;
  uint32_t data_ = 0;
  uint32_t dividers_[2] = {};
  uint32_t timeout_bits_ = 0;
  uint8_t divider_count_ = 0;
  uint8_t channel_;
  bool exists_ = false;
};

}  // namespace hardware::intel_display_legacy
