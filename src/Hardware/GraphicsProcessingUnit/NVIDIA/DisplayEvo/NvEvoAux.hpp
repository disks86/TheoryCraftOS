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

// The DisplayPort AUX channel of the display (docs/Hardware/Nvidia/DisplayEvo.md 12.11, 5.9, 14.5): one transaction as 12.11.2 gives
// it (acquire the channel, check the sink, turn auto-DPCD off, data, control word, address, reset, start, status, retries, release) for
// the G94-style block (G94 to GK1xx, 0xe4c0) and the GM200 block (0xd930); native DPCD reads and writes (hardware::IDpcdAux) and I2C over
// AUX (hardware::II2cBus) on top of it; the mode of a shared I2C/AUX pad (12.11.3); and the plug, unplug, IRQ and done interrupts
// (12.11.4).
//
// Locking: one channel is used by one thread at a time, and a shared pad's I2C bus and AUX channel are serialized by their owner. The
// transaction waits through ITimeSource. NvEvoAuxInterrupts::service() only reads and writes the status register: it may run in the fast
// interrupt routine; init() and set() do read-modify-writes of the enable register and are serialized by the owner.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// AUX channels of the chip: 0 (no AUX: NV04, NV50, G84, GT200, GF117, GSP-only chips), 4 on the G94-style block, 8 from GM200 (1.1).
uint32_t nv_evo_aux_channels(const NvEvoChip& chip);
// The register block of channel `ch` (12.11.1).
uint32_t nv_evo_aux_base(const NvEvoChip& chip, uint32_t ch);

// Shared pad modes (12.11.3). The pad index is the AUX channel whose pad it is.
enum class NvEvoPadMode : uint8_t { Off, I2c, Aux };
[[nodiscard]] NvEvoStatus nv_evo_pad_mode(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t pad, NvEvoPadMode mode);

// Request types (12.11.1, control bits 15:12).
namespace aux_request {
inline constexpr uint8_t kI2cWrite = 0, kI2cRead = 1, kI2cWriteStatus = 2, kMot = 4, kNativeWrite = 8, kNativeRead = 9;
}
// Reply codes (status bits 19:16).
namespace aux_reply {
inline constexpr uint8_t kAck = 0, kNack = 1, kDefer = 2, kI2cNack = 4, kI2cDefer = 8;
}

struct NvEvoAuxResult {
  uint8_t reply = 0;     // status bits 19:16 of the last attempt
  uint8_t bytes = 0;     // bytes received (status bits 4:0), at most the size asked for
  uint8_t attempts = 0;
};

class NvEvoAux final : public hardware::IDpcdAux, public hardware::II2cBus {
 public:
  static constexpr uint32_t kMaxBytes = 16, kRetries = 32;
  static constexpr uint32_t kAcquireUs = 1000, kTransferUs = 2000, kRetryDelayUs = 400, kPollUs = 10;

  // `shared_pad`: the channel's pad is a hybrid one; it is switched to AUX mode before every transaction. `gsp_rm`: GSP-RM drives the
  // GM200 I2C/AUX block (1.1), every call answers GspOwned.
  NvEvoAux(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, uint32_t channel, bool shared_pad = false,
           bool gsp_rm = false);

  // One transaction of 12.11.2: `type` (aux_request), `address` (20-bit DPCD address or 7-bit I2C address), `write` for a write
  // (at most 16 bytes) or `read` for a read (its size is the length asked for, at most 16). Both empty sends an address-only
  // transaction (GF119+ only, Unsupported before). With `retry` any reply other than ACK is retried up to 32 times, 400 us apart.
  // Ok means the transfer completed: the reply (which may be a NACK or DEFER) is in `out`. NoDevice when no sink is plugged (status bit
  // 28), Timeout when the channel was never granted, BusError when the last attempt failed (timeout or error bits).
  [[nodiscard]] NvEvoStatus transaction(uint8_t type, uint32_t address, ConstByteView write, ByteView read, bool retry, NvEvoAuxResult& out);

  // Native DPCD access in chunks of 16 bytes, each retried; Nack for an AUX NACK, BusError for a DEFER that never ended or a reply
  // without data.
  [[nodiscard]] NvEvoStatus read_dpcd(uint32_t address, ByteView out);
  [[nodiscard]] NvEvoStatus write_dpcd(uint32_t address, ConstByteView data);
  bool dpcd_read(uint32_t address, ByteView out) override { return read_dpcd(address, out) == NvEvoStatus::Ok; }
  bool dpcd_write(uint32_t address, ConstByteView data) override { return write_dpcd(address, data) == NvEvoStatus::Ok; }

  // I2C over AUX (12.11.2): every message in chunks of at most 16 bytes, MOT on all but the last chunk of the transfer. An empty message
  // is an address-only transaction, which only GF119 and later can send (Unsupported before). After a failure in the middle of a
  // transfer a GF119+ channel sends an address-only stop so that the sink's I2C bus is released.
  [[nodiscard]] NvEvoStatus i2c_xfer(ArrayView<const II2cBus::Message> messages);
  bool transfer(ArrayView<II2cBus::Message> messages) override { return i2c_xfer(messages) == NvEvoStatus::Ok; }

  uint32_t channel() const { return channel_; }

 private:
  [[nodiscard]] NvEvoStatus acquire();
  void release();
  [[nodiscard]] NvEvoStatus attempt(uint8_t type, uint32_t address, ConstByteView write, ByteView read, NvEvoAuxResult& out);
  [[nodiscard]] NvEvoStatus usable() const;
  [[nodiscard]] NvEvoStatus i2c_chunk(uint8_t type, uint8_t address, ConstByteView write, ByteView read, uint8_t& got);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoChip chip_;
  uint32_t channel_;
  uint32_t base_;
  bool shared_pad_;
  bool gsp_rm_;
  bool gm200_;
  bool auto_dpcd_;          // the block has the auto-DPCD bit (GK110+)
  bool auto_dpcd_was_on_ = false;
};

// AUX interrupt events (12.11.4), the nibble of one channel.
namespace aux_event {
inline constexpr uint8_t kPlug = 1, kUnplug = 2, kIrq = 4, kDone = 8;
}

// What one service() call saw: nibble ch = events of channel ch (aux_event bits).
struct NvEvoAuxEvents {
  uint32_t nibbles = 0;
  uint8_t of(uint32_t ch) const { return ch < 8 ? (nibbles >> (ch * 4u)) & 0xfu : 0u; }
  bool any() const { return nibbles != 0; }
};

class NvEvoAuxInterrupts {
 public:
  NvEvoAuxInterrupts(driver::IRegisterSpace& bar0, const NvEvoChip& chip, bool gsp_rm = false);
  // Disables every event of every channel and clears what is pending (12.11.4).
  [[nodiscard]] NvEvoStatus init();
  // Sets or clears `events` (aux_event bits) in channel `ch`'s nibble of the enable register. GK104 and later have no enable for the done
  // event: Unsupported when it is asked for there.
  [[nodiscard]] NvEvoStatus set(uint32_t ch, uint8_t events, bool enable);
  // Reads status, reports status & enable, writes the status value read back. DeviceLost on all-ones.
  [[nodiscard]] NvEvoStatus service(NvEvoAuxEvents& out);

 private:
  [[nodiscard]] NvEvoStatus usable() const;

  driver::IRegisterSpace& bar0_;
  NvEvoChip chip_;
  uint32_t status_reg_ = 0;
  uint32_t enable_reg_ = 0;
  bool gsp_rm_;
};

}  // namespace hardware::nv_evo
