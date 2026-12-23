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

// The DisplayPort AUX channel engines of the display block (docs/Hardware/AMD/DisplayCore.md 12.14): initialisation, the RX timeout,
// arbitration with the DMCU/DMUB, one software transaction (header, data, GO, the status checks and the reply read-back) and the retry
// policy, with native DPCD reads and writes and I2C over AUX on top. AmdDisplayAuxChannel binds one engine to the IDpcdAux and II2cBus
// interfaces the link trainer and the EDID reader use.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

// Request codes (the byte is code << 4) and reply codes (reply byte >> 4).
inline constexpr uint8_t kAuxNativeWrite = 0x8, kAuxNativeRead = 0x9;
inline constexpr uint8_t kAuxI2cWrite = 0x0, kAuxI2cRead = 0x1, kAuxI2cWriteStatus = 0x2, kAuxI2cMot = 0x4;
inline constexpr uint8_t kAuxReplyAck = 0, kAuxReplyNack = 1, kAuxReplyDefer = 2, kAuxReplyI2cNack = 4, kAuxReplyI2cDefer = 8;
inline constexpr uint32_t kAuxMaxPayload = 16;
inline constexpr uint32_t kAuxDefaultTimeoutUs = 552;   // length 69, multiplier 0
inline constexpr uint32_t kAuxLttprTimeoutUs = 3200;

// AUX_RX_TIMEOUT_LEN and _MUL for a timeout (12.14); false above 127 x 64 us or for 0.
[[nodiscard]] bool amd_display_aux_timeout_fields(uint32_t timeout_us, uint32_t* length, uint32_t* multiplier);

// What one transaction ended with.
enum class AmdAuxOutcome : uint8_t { Reply, Timeout, Invalid, Disconnected };
struct AmdAuxTransaction {
  uint8_t command = 0;          // the 4-bit request code
  uint32_t address = 0;         // 20 bits (DPCD) or the 7-bit I2C address
  ConstByteView write;          // the data of a write (at most 16 bytes)
  uint32_t read_length = 0;     // the bytes a read asks for (at most 16)
};
struct AmdAuxResult {
  AmdAuxOutcome outcome = AmdAuxOutcome::Invalid;
  uint8_t reply = 0;            // the reply code (byte >> 4)
  uint32_t data_bytes = 0;      // reply bytes after the reply code (copied to the read buffer)
};

// The golden-table AUX PHY values of a DCN 2.0 VBIOS (dc_golden_table_ver > 0).
struct AmdDisplayAuxGolden {
  uint32_t rx_control0, tx_control, rx_control1;
};

class AmdDisplayAux {
 public:
  AmdDisplayAux(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), version_(version), group_(amd_dcn_group(version)) {}

  // 12.14 Init for AUX engine `aux` on HPD line `hpd` with DIG `dig` (TMDS_CTL0 on DCN 2.0+). `golden` only on DCN 2.0.
  [[nodiscard]] AmdDisplayStatus init(uint32_t aux, uint32_t hpd, uint32_t dig, const AmdDisplayAuxGolden* golden = nullptr);
  [[nodiscard]] AmdDisplayStatus set_timeout(uint32_t aux, uint32_t timeout_us);
  // Arbitration with the DMCU/DMUB: Timeout when the engine stays the DMCU's.
  [[nodiscard]] AmdDisplayStatus acquire(uint32_t aux);
  [[nodiscard]] AmdDisplayStatus release(uint32_t aux);
  // One attempt (steps 1 to 7); `read` receives the reply data (at most its size). Not Ok only for a missing register or a bad request.
  [[nodiscard]] AmdDisplayStatus transact(uint32_t aux, const AmdAuxTransaction& request, ByteView read, AmdAuxResult* result);
  // With the retry policy: native reads and writes of any length (16-byte transactions); Failed on NACK, a gone sink or invalid
  // replies past the retries; Timeout past the timeout and defer retries.
  [[nodiscard]] AmdDisplayStatus native_read(uint32_t aux, uint32_t address, ByteView out);
  [[nodiscard]] AmdDisplayStatus native_write(uint32_t aux, uint32_t address, ConstByteView data);
  // I2C over AUX: every message with MOT, then the stop (a zero-length transaction without MOT), also after a failure.
  [[nodiscard]] AmdDisplayStatus i2c_transfer(uint32_t aux, ArrayView<II2cBus::Message> messages);

 private:
  // One transaction with the retries. `partial` gets the data bytes of a read (or the I2C write progress).
  [[nodiscard]] AmdDisplayStatus with_retries(uint32_t aux, const AmdAuxTransaction& request, ByteView read, AmdAuxResult* result);
  [[nodiscard]] AmdDisplayStatus i2c_chunk(uint32_t aux, uint8_t address, bool read, ByteView data);
  [[nodiscard]] uint64_t rx_timeout_us(uint32_t aux);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
  AmdDcnGroup group_;
};

// One AUX engine as the link trainer's IDpcdAux and the EDID reader's II2cBus. Transfers on one channel are serialised.
class AmdDisplayAuxChannel final : public IDpcdAux, public II2cBus {
 public:
  AmdDisplayAuxChannel(AmdDisplayAux& engine, uint32_t aux) : engine_(engine), aux_(aux) {}
  bool dpcd_read(uint32_t address, ByteView out) override;
  bool dpcd_write(uint32_t address, ConstByteView data) override;
  bool transfer(ArrayView<Message> messages) override;

 private:
  AmdDisplayAux& engine_;
  uint32_t aux_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_display
