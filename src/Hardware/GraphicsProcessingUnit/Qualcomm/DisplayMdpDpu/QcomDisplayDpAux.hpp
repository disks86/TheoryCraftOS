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

// The DisplayPort AUX channel of the Qualcomm DP / eDP controller (docs/Hardware/Qualcomm/DisplayMdpDpu.md 13.4, 12.7.1 step 4;
// DpRegisters companion): enable / disable / reset, native and I2C-over-AUX requests through the 128-byte command FIFO, the wait for
// the AUX interrupt (250 ms) and its decode in priority order, the reply read with the FIFO index check (short replies), the PHY AUX
// interrupt clear, the PHY recalibration after every fifth consecutive failed native request, the AUX reset after a failure while the
// link is connected, the DPCD access of IDpcdAux (16-byte pieces, retried on DEFER) and the EDID read over I2C-over-AUX (address
// 0x50, segment pointer 0x30, 16-byte steps).
//
// Concurrency: one thread (the display path's, serialized) issues requests; the interrupt routine runs DpController::handle_interrupt()
// and the request waits on its AUX counter. Without an attached interrupt line (`delivered` false) the wait calls the handler itself.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpController.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

enum class DpAuxResult : uint8_t {
  Ack,           // done; `bytes` says how much of a read came (a short reply has fewer)
  Nack,          // the sink refused (NACK, NACK_DEFER, WRONG_ADDR, I2C NACK, I2C DEFER with DONE, or a PHY AUX error)
  Defer,         // I2C DEFER: try again
  Timeout,       // the hardware reported an AUX timeout, or no interrupt came within 250 ms (then the channel is reset)
  BadArgument,   // too long (native 16, I2C 128 bytes; header plus write data at most 128), or no buffer
  NotReady,      // not initialized, or a DP (not eDP) link with transfers off (nothing connected)
  DeviceGone,    // the controller reads all ones
};

struct DpAuxReply {
  DpAuxResult result = DpAuxResult::NotReady;
  uint32_t bytes = 0;
};

// The PHY recalibration that 13.4 step 5 asks for (15.8 step 9: the QMP V3 PHY cycles AUX_CFG1); the DP PHY implements it.
class IDpAuxPhyCalibration {
 public:
  virtual void calibrate_aux() = 0;

 protected:
  IDpAuxPhyCalibration() = default;
  ~IDpAuxPhyCalibration() = default;
};

class DpAux final : public IDpcdAux {
 public:
  static constexpr uint32_t kNativeMax = 16, kI2cMax = 128, kFifoBytes = 128, kHeaderBytes = 4;
  static constexpr uint32_t kWaitUs = 250'000;       // 13.4 step 2
  static constexpr uint32_t kPollUs = 100;           // the wait loop's interval (the document gives none)
  static constexpr uint32_t kResetHoldUs = 1'000;    // 13.4 step 1
  static constexpr uint32_t kFailuresPerCalibration = 5;
  static constexpr uint32_t kRetries = 32;           // DEFER / time-out retries of one DPCD piece or EDID step
  static constexpr uint32_t kRetryDelayUs = 500;
  static constexpr uint8_t kEdidAddress = 0x50, kSegmentAddress = 0x30;

  DpAux(DpController& controller, driver::ITimeSource& time, bool delivered, IDpAuxPhyCalibration* calibration = nullptr)
      : controller_(controller), regs_(controller.aux_space()), time_(time), delivered_(delivered), calibration_(calibration) {}

  // 13.4 step 1 (RESET pulse, TIMEOUT_COUNT and AUX_LIMITS 0xffff, ENABLE); the failure count starts at 0.
  void init();
  // ENABLE cleared; requests answer NotReady.
  void deinit();
  // AUX_CTRL RESET for 1 ms (ENABLE kept); also clears pending HPD interrupts in the hardware.
  void reset();
  // DP only: transfers are allowed while something is connected (the hot plug side switches this); eDP ignores it.
  void set_transfers_enabled(bool on) { transfers_enabled_ = on; }
  bool initialized() const { return initialized_; }
  uint32_t consecutive_failures() const { return failures_; }

  // One request each (13.4 steps 2 to 5). A zero-length request is an address-only transaction that the controller does not send:
  // it answers Ack without touching the hardware.
  [[nodiscard]] DpAuxReply native_read(uint32_t address, ByteView out);
  [[nodiscard]] DpAuxReply native_write(uint32_t address, ConstByteView data);
  [[nodiscard]] DpAuxReply i2c_read(uint8_t address, ByteView out);
  [[nodiscard]] DpAuxReply i2c_write(uint8_t address, ConstByteView data);

  // IDpcdAux: the whole range in pieces of at most 16 bytes, a short reply continued where it stopped, DEFER and time-outs retried
  // (32 times per piece, 500 us apart); NACK or a bad request ends it.
  bool dpcd_read(uint32_t address, ByteView out) override;
  bool dpcd_write(uint32_t address, ConstByteView data) override;

  // The EDID: block 0, then as many extension blocks as its byte 126 announces and `out` holds (whole blocks; at most 256). For each
  // 16-byte step: the segment pointer (blocks 2 and up), the offset, then a 16-byte read. `*bytes` gets the length read (a multiple
  // of 128). False when block 0 could not be read or `out` is shorter than one block.
  [[nodiscard]] bool read_edid(ByteView out, uint32_t* bytes);

 private:
  [[nodiscard]] DpAuxReply transfer(bool native, bool read, uint32_t address, ByteView rx, ConstByteView tx);
  void clear_phy_interrupts();
  [[nodiscard]] DpAuxResult wait_and_decode(bool native);
  uint32_t read_reply(ByteView out);
  [[nodiscard]] bool i2c_step(uint8_t segment, uint8_t offset, ByteView out);

  DpController& controller_;
  driver::IRegisterSpace& regs_;
  driver::ITimeSource& time_;
  bool delivered_;
  IDpAuxPhyCalibration* calibration_;
  bool initialized_ = false;
  bool transfers_enabled_ = false;
  uint32_t failures_ = 0;
};

}  // namespace hardware::qcom_display
