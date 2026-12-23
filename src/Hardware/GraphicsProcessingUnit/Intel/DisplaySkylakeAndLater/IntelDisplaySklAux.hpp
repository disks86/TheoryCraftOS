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

// The DisplayPort AUX channels of the display engine (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.1).
//
//   IntelDisplaySklAux           the hardware engine: the DP_AUX_CH_CTL / DATA1..5 transfer of up to 20 bytes each way (steps 1-8),
//                                the Skylake-class DDI_AUX_MUTEX, the AUX message header and reply byte
//   IntelDisplaySklAuxChannel    one channel as the rest of the OS uses it: native DPCD reads and writes (IDpcdAux) with the sink's
//                                DEFER retries, and I2C over AUX (II2cBus), so that i2c_edid reads an EDID through it
//
// Channels are numbered as the interrupt code numbers them: A = 0 ... I = 8; on version 12-13 the Type-C channels USBC1-6 are 3-8
// (they reuse the D-I slots); on version 14+ USBC1-4 are 3-6 and there is no channel C.
//
// The power side of step 1 (the AUX power well, eDP VDD) and of the PRM rule (DC5/DC6 off; PSR/GTC off on 11+) belongs to the family
// unit, which knows the port: it implements IntelDisplaySklAuxHooks. Every transaction on one channel holds that channel's mutex, so two
// threads never interleave their DATA writes; different channels run in parallel. The waits may sleep: no caller may hold a spin lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] AuxStatus : uint8_t {
  Ok,
  NoChannel,          // the channel does not exist on this version
  PowerFailed,        // the hooks could not power the channel (step 1)
  Busy,               // SEND_BUSY stayed set before the request (step 2), or never cleared after five tries (step 7)
  MutexTimeout,       // Skylake class: DDI_AUX_MUTEX stayed held by PSR/GTC
  TimedOut,           // the sink did not answer: the time-out error bit (step 8)
  ReceiveError,       // the reply was corrupt: the receive error bit (step 8)
  InvalidReply,       // a received size of 0 or above 20 (step 8)
  TooLong,            // more than 20 bytes to send, or a payload above 16
  DeviceNotAnswering, // DP_AUX_CH_CTL read all-ones
  // The DisplayPort protocol above the hardware (the reply code of byte 0).
  Nack,               // native or I2C NACK
  Deferred,           // the sink kept answering DEFER through every retry
};
const char* aux_status_name(AuxStatus status);

// Step 1 and the PRM rules around a transaction, done by the unit that owns the port.
class IntelDisplaySklAuxHooks {
 public:
  // Before a transaction on `channel`: hold its AUX power well (and an eDP panel's VDD); when `block_dc`, keep DC5/DC6 off; on version 11+
  // PSR1/PSR2/GTC of the DDI off. False: the transaction is not started (AuxStatus::PowerFailed) and aux_end is not called.
  [[nodiscard]] virtual bool aux_begin(uint8_t channel, bool block_dc) = 0;
  virtual void aux_end(uint8_t channel, bool block_dc) = 0;

 protected:
  IntelDisplaySklAuxHooks() = default;
  ~IntelDisplaySklAuxHooks() = default;
};

class IntelDisplaySklAux {
 public:
  static constexpr uint8_t kChannels = 9;
  static constexpr uint32_t kMaxBytes = 20;           // each way, DATA1..5
  static constexpr uint32_t kMaxPayload = 16;         // DisplayPort: data bytes of one request
  static constexpr uint32_t kHeaderBytes = 4, kBareAddressBytes = 3;
  static constexpr uint32_t kIdleWaitUs = 3'000, kIdlePollUs = 1'000;   // step 2
  static constexpr uint32_t kDoneWaitUs = 10'000, kDonePollUs = 10;     // step 5
  static constexpr uint32_t kTries = 5, kReceiveErrorPauseUs = 500;     // step 7
  static constexpr uint32_t kMutexPollUs = 500, kMutexWaitUs = 10'000;  // DDI_AUX_MUTEX
  static constexpr uint32_t kSyncPulses = 32, kFastWakePulses = 18, kFastWakePulsesQuirk = 20;
  // DDI_AUX_MUTEX (Skylake class, DDI A-D): DP_AUX_CH_CTL + 0x1C; bit 31 enable, bit 30 status (write one to clear).
  static constexpr uint32_t kMutexOffset = 0x1C, kMutexEnable = 1u << 31, kMutexStatus = 1u << 30;

  // DisplayPort AUX request codes (the high nibble of header byte 0) and reply codes (the high nibble of reply byte 0).
  static constexpr uint8_t kI2cWrite = 0x0, kI2cRead = 0x1, kI2cWriteStatusUpdate = 0x2, kI2cMot = 0x4, kNativeWrite = 0x8, kNativeRead = 0x9;
  static constexpr uint8_t kNativeReplyMask = 0x3, kNativeAck = 0x0, kNativeNack = 0x1, kNativeDefer = 0x2;
  static constexpr uint8_t kI2cReplyMask = 0xC, kI2cAck = 0x0, kI2cNack = 0x4, kI2cDefer = 0x8;

  IntelDisplaySklAux(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklAuxHooks& hooks)
      : r_(registers), time_(time), info_(info), hooks_(hooks) {}

  // DP_AUX_CH_CTL of a channel (the table of 12.16.1), or reg::kNoRegister. DATA1..5 follow at +4..+0x14.
  [[nodiscard]] static uint32_t ctl_offset(const DisplayInfo& info, uint8_t channel);
  [[nodiscard]] bool has_channel(uint8_t channel) const { return ctl_offset(info_, channel) != 0xFFFFFFFFu; }
  // Whether DC5/DC6 must be off around a transaction on `channel` (DDI A's channel; every channel from version 12).
  [[nodiscard]] bool blocks_dc(uint8_t channel) const { return info_.version >= 12 || channel == 0; }
  // Whether the Skylake-class DDI_AUX_MUTEX exists for `channel` (version 9 Skylake, Kaby Lake, Coffee Lake, Comet Lake; DDI A-D).
  [[nodiscard]] bool has_hw_mutex(uint8_t channel) const;

  // Per-channel settings. Thunderbolt IO: the Type-C port is in TBT-alt mode (version 11+). Fast-wake quirk: 20 fast-wake sync pulses
  // instead of 18 (the panel quirk of 16.1). Hardware mutex: PSR/PSR2/GTC run on this channel, so every transaction takes DDI_AUX_MUTEX;
  // false when the part has no such mutex. A channel that does not exist is refused.
  [[nodiscard]] bool set_thunderbolt(uint8_t channel, bool on);
  [[nodiscard]] bool set_fast_wake_quirk(uint8_t channel, bool on);
  [[nodiscard]] bool set_hw_mutex(uint8_t channel, bool on);

  // The DP_AUX_CH_CTL value that starts a transfer of `send_bytes` (step 4).
  [[nodiscard]] uint32_t send_control(uint8_t channel, uint32_t send_bytes, bool aksv) const;

  // Steps 1-8: sends `send` (1..20 bytes) and receives the reply into `recv` (at most its size; *received gets the count).
  // `aksv`: the AKSV select bit (HDCP 1.4 over DP has the hardware send An/Aksv).
  [[nodiscard]] AuxStatus transfer(uint8_t channel, ConstByteView send, ByteView recv, uint32_t* received, bool aksv = false);

  // One DisplayPort AUX request: the header of step 3 and the reply byte. `request` is a request code (I2C ones may carry kI2cMot).
  // A write request sends `out`, a read request asks for in.size() bytes into `in` (0..16 bytes; 0 is an address-only request).
  // *reply gets the reply nibble; *done the bytes the sink took (a write: all of them unless it answered a short ACK with a count) or
  // gave (a read).
  [[nodiscard]] AuxStatus message(uint8_t channel, uint8_t request, uint32_t address, ConstByteView out, ByteView in, uint8_t* reply, uint32_t* done,
                                  bool aksv = false);
  static constexpr bool is_read(uint8_t request) { return (request & ~kI2cMot) == kI2cRead || request == kNativeRead; }

 private:
  struct ChannelState {
    kernel::Mutex mutex;
    bool thunderbolt = false, fast_wake_quirk = false, hw_mutex = false;
  };
  AuxStatus transfer_locked(uint8_t channel, ConstByteView send, ByteView recv, uint32_t* received, bool aksv);
  AuxStatus take_hw_mutex(uint32_t mutex_reg);

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklAuxHooks& hooks_;
  ChannelState channels_[kChannels];
};

// One AUX channel as DPCD access and as an I2C bus (I2C over AUX, DisplayPort 1.2 2.7.7).
//
// Native requests are retried while the sink answers DEFER (kNativeTries, 500 µs apart) and fail on NACK. An I2C message is an
// address-only request with MOT set, its data in 16-byte requests (a partial reply continues where the sink stopped; a partial write is
// followed by WRITE_STATUS_UPDATE requests), and the transfer ends with an address-only request without MOT, also after a failure. I2C
// requests are tried kI2cTries times, plus one more per I2C DEFER up to kI2cTries of those.
class IntelDisplaySklAuxChannel final : public II2cBus, public IDpcdAux {
 public:
  static constexpr uint32_t kNativeTries = 32, kI2cTries = 7, kDeferPauseUs = 500;

  IntelDisplaySklAuxChannel(IntelDisplaySklAux& aux, driver::ITimeSource& time, uint8_t channel) : aux_(aux), time_(time), channel_(channel) {}

  bool dpcd_read(uint32_t address, ByteView out) override;
  bool dpcd_write(uint32_t address, ConstByteView data) override;
  bool transfer(ArrayView<Message> messages) override;

  // The same with the reason of a failure.
  [[nodiscard]] AuxStatus native_read(uint32_t address, ByteView out);
  [[nodiscard]] AuxStatus native_write(uint32_t address, ConstByteView data);
  [[nodiscard]] AuxStatus i2c_transfer(ArrayView<Message> messages);

  uint8_t channel() const { return channel_; }

 private:
  AuxStatus native(uint8_t request, uint32_t address, ConstByteView out, ByteView in);
  AuxStatus i2c_request(uint8_t* request, uint8_t address, ByteView data, uint32_t* done);
  AuxStatus i2c_message(const Message& message);

  IntelDisplaySklAux& aux_;
  driver::ITimeSource& time_;
  uint8_t channel_;
};

}  // namespace hardware::intel_display_skl
