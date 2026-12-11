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
// USB smart-card readers of the Chip/Smart Card Interface Devices class (CCID, USB device class specification revision 1.1): the
// interface of class 0x0B (or a vendor-specific one carrying the CCID class descriptor, as some early readers have), its bulk OUT and
// bulk IN endpoints that carry the commands and their answers, and its optional interrupt IN endpoint that reports card insertions and
// removals (RDR_to_PC_NotifySlotChange) and hardware errors.
//
// The class descriptor (parse_ccid_descriptor) says what the reader does by itself (dwFeatures) and what is left to the host:
//   * the exchange level: TPDU (the host runs T=0 headers and procedure-byte results, or the T=1 block protocol of T1.hpp), short APDU,
//     or short and extended APDU (an extended APDU, and any message longer than dwMaxCCIDMessageLength, goes in chained XfrBlocks:
//     wLevelParameter 1/3/2, and an answer in parts is gathered by asking with wLevelParameter 0x10);
//   * the activation: the voltage is chosen by the host (5 V, then 3 V, then 1.8 V, as bVoltageSupport allows) unless the reader selects it;
//   * the parameters: unless the reader negotiates them (automatic parameter negotiation or automatic PPS), the host sends PPS for the
//     card's TA1 when the reader can run it (the rate from dwDefaultClock within dwMaxDataRate) and SetParameters with the ATR's values;
//   * the T=1 IFSD: sent as the first block unless the reader does it (automatic IFSD exchange).
// A command whose answer asks for more time (bmCommandStatus 2) is waited for; one that fails on the bus is ended with the class request
// ABORT and PC_to_RDR_Abort (CCID 5.3.1). Readers with a PIN pad (bPINSupport) take PC/SC part 10 VERIFY_PIN_DIRECT and MODIFY_PIN_DIRECT
// as PC_to_RDR_Secure; FEATURE_CCID_ESC_COMMAND goes to PC_to_RDR_Escape.
//
// Each slot of a reader (bMaxSlotIndex + 1 of them) is an ISmartCardReader of its own; the commands of the slots of one reader are sent
// one at a time.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Usb/IUsbHostController.hpp"
#include "Kernel/Sync.hpp"
#include "SmartCard/ISmartCardReader.hpp"
#include "SmartCard/T1.hpp"
#include "Utility/UniquePointer.hpp"

namespace smartcard {

// dwFeatures bits.
namespace ccid_feature {
constexpr uint32_t kAutoConfigFromAtr = 0x00000002, kAutoActivation = 0x00000004, kAutoVoltage = 0x00000008, kAutoClock = 0x00000010,
                   kAutoBaudRate = 0x00000020, kAutoParameters = 0x00000040, kAutoPps = 0x00000080, kClockStop = 0x00000100,
                   kNadOtherThanZero = 0x00000200, kAutoIfsd = 0x00000400, kLevelMask = 0x00070000, kTpdu = 0x00010000, kShortApdu = 0x00020000,
                   kExtendedApdu = 0x00040000, kUsbWakeUp = 0x00100000;
}
// Message types.
namespace ccid_message {
constexpr uint8_t kSetParameters = 0x61, kIccPowerOn = 0x62, kIccPowerOff = 0x63, kGetSlotStatus = 0x65, kSecure = 0x69, kT0Apdu = 0x6A,
                  kEscape = 0x6B, kGetParameters = 0x6C, kResetParameters = 0x6D, kIccClock = 0x6E, kXfrBlock = 0x6F, kMechanical = 0x71,
                  kAbort = 0x72, kSetDataRateAndClock = 0x73;
constexpr uint8_t kDataBlock = 0x80, kSlotStatus = 0x81, kParameters = 0x82, kEscapeReply = 0x83, kDataRateAndClock = 0x84;
constexpr uint8_t kNotifySlotChange = 0x50, kHardwareError = 0x51;
}  // namespace ccid_message
// bError values (CCID 6.2.6).
namespace ccid_error {
constexpr uint8_t kCmdAborted = 0xFF, kIccMute = 0xFE, kXfrParityError = 0xFD, kXfrOverrun = 0xFC, kHwError = 0xFB, kBadAtrTs = 0xF8,
                  kBadAtrTck = 0xF7, kIccProtocolNotSupported = 0xF6, kIccClassNotSupported = 0xF5, kProcedureByteConflict = 0xF4,
                  kDeactivatedProtocol = 0xF3, kBusyWithAutoSequence = 0xF2, kPinTimeout = 0xF0, kPinCancelled = 0xEF, kCmdSlotBusy = 0xE0,
                  kCmdNotSupported = 0x00;
}

struct CcidDescriptor {
  uint16_t version = 0;              // bcdCCID
  uint8_t max_slot_index = 0;
  uint8_t voltage_support = 0;       // 1: 5 V, 2: 3 V, 4: 1.8 V
  uint32_t protocols = 0;            // bit 0 T=0, bit 1 T=1
  uint32_t default_clock_khz = 0, maximum_clock_khz = 0;
  uint8_t clocks_supported = 0;
  uint32_t data_rate = 0, max_data_rate = 0;
  uint8_t data_rates_supported = 0;
  uint32_t max_ifsd = 0;
  uint32_t synch_protocols = 0;
  uint32_t mechanical = 0;           // 1 accept, 2 eject, 4 capture, 8 lock/unlock
  uint32_t features = 0;
  uint32_t max_message_length = 0;   // dwMaxCCIDMessageLength (header included)
  uint8_t class_get_response = 0, class_envelope = 0;
  uint16_t lcd_layout = 0;
  uint8_t pin_support = 0;           // 1: verification, 2: modification
  uint8_t max_busy_slots = 0;
  uint32_t level() const { return features & ccid_feature::kLevelMask; }
};

// The 54-byte CCID class descriptor (bDescriptorType 0x21). False if it is not one or its values cannot work (no protocol, a message length
// that does not hold a header and one short APDU, no slot voltage).
[[nodiscard]] bool parse_ccid_descriptor(ConstByteView descriptor, CcidDescriptor* out);

struct CcidFunction {
  uint8_t configuration = 0, interface_number = 0;
  uint8_t bulk_in = 0, bulk_out = 0, interrupt_in = 0;   // interrupt_in 0: none (presence is then polled)
  uint16_t bulk_in_max_packet = 0, bulk_out_max_packet = 0, interrupt_max_packet = 0;
  uint8_t interrupt_interval = 0;
  CcidDescriptor descriptor;
};
// The first CCID interface of a configuration with its endpoints. False if there is none. The configuration is untrusted.
[[nodiscard]] bool find_ccid_function(ConstByteView configuration, CcidFunction* out);

// A bulk OUT message (CCID 6.1): the 10-byte header and `data` into `out`; its length, or 0 if it does not fit.
uint32_t build_ccid_message(uint8_t type, uint8_t slot, uint8_t sequence, uint8_t p1, uint8_t p2, uint8_t p3, ConstByteView data, ByteView out);

struct CcidReply {
  uint8_t type = 0, slot = 0, sequence = 0;
  uint8_t status = 0, error = 0, specific = 0;   // bStatus, bError, and the type's last byte (bChainParameter, bClockStatus, bProtocolNum)
  ConstByteView data;
  uint8_t icc_status() const { return status & 3; }         // 0 active, 1 present and inactive, 2 absent
  uint8_t command_status() const { return status >> 6; }   // 0 done, 1 failed (bError), 2 more time asked for
};
// A bulk IN message: the header and dwLength bytes of data exactly. False if it is short or longer than it says.
[[nodiscard]] bool parse_ccid_reply(ConstByteView message, CcidReply* out);

// An interrupt IN message: for NotifySlotChange, *present and *changed get the bits of slots 0..31 (slots past `slots` ignored). False
// for anything else; *hardware_error_slot is set (and true returned) for a HardwareError message instead.
[[nodiscard]] bool parse_ccid_notification(ConstByteView message, uint32_t slots, uint32_t* present, uint32_t* changed, int32_t* hardware_error_slot);

class CcidDevice;

class CcidSlot final : public ISmartCardReader, private IBlockLink {
 public:
  CcidSlot(CcidDevice& device, uint8_t slot);

  StringView name() const override;
  const ReaderInfo& info() const override;
  bool connected() const override;
  bool card_present() override;
  uint32_t card_events() const override { return __atomic_load_n(&events_, __ATOMIC_ACQUIRE); }
  [[nodiscard]] uint32_t power_on(bool warm, Atr* atr) override;
  [[nodiscard]] uint32_t power_off() override;
  [[nodiscard]] uint32_t set_protocol(uint32_t protocol) override;
  const CardParameters& parameters() const override { return parameters_; }
  [[nodiscard]] uint32_t transmit(ConstByteView command, ByteBuffer* response) override;
  [[nodiscard]] uint32_t eject() override;
  [[nodiscard]] uint32_t control(uint32_t code, ConstByteView in, ByteBuffer* out) override;
  void set_suppress_ifs_request(bool suppress) override { suppress_ifs_ = suppress; }

  uint8_t slot() const { return slot_; }
  // From the device: the slot's card came or went (a notification), or its status was read.
  void note_presence(bool present, bool changed);

 private:
  friend class CcidDevice;
  LinkResult exchange(ConstByteView block, ByteView reply, uint32_t* length, uint8_t wtx) override;
  uint32_t transmit_t0_tpdu(ConstByteView command, ByteBuffer* response);
  uint32_t transmit_apdu_level(ConstByteView command, ByteBuffer* response);
  uint32_t secure(uint8_t operation, ConstByteView structure, bool modify, ByteBuffer* out);
  uint32_t parameters_message(uint32_t protocol, uint8_t ta1, uint8_t out[7], uint32_t* length) const;

  CcidDevice& device_;
  uint8_t slot_;
  bool present_ = false;
  bool active_ = false;
  bool suppress_ifs_ = false;
  uint32_t events_ = 0;
  Atr atr_;
  CardParameters parameters_;
  T1Protocol t1_;
};

class CcidDevice {
 public:
  static constexpr uint32_t kMaxSlots = 8;
  static constexpr uint32_t kMaxMessage = 65536;   // bulk transfers stay within one 64 KiB window

  // The CCID reader on a root port (configured, endpoints started, slots looked at); null if it is none or cannot be served.
  static UniquePointer<CcidDevice> open_device(hardware::IUsbHostController& host, uint32_t port, allocators::IAllocator& allocator);
  // Whether the device on `port` has a CCID interface (and which), without touching it.
  static bool is_ccid(hardware::IUsbHostController& host, uint32_t port, uint8_t* interface_number);

  CcidDevice(hardware::IUsbHostController& host, uint32_t port, const CcidFunction& function, allocators::IAllocator& allocator);
  ~CcidDevice();
  CcidDevice(const CcidDevice&) = delete;
  CcidDevice& operator=(const CcidDevice&) = delete;

  [[nodiscard]] bool initialize();
  bool connected() const { return !gone_ && host_.port_generation(port_) == generation_; }
  uint32_t slot_count() const { return slot_count_; }
  CcidSlot* slot(uint32_t index) { return index < slot_count_ ? slots_[index].get() : nullptr; }
  const CcidDescriptor& descriptor() const { return function_.descriptor; }
  const ReaderInfo& info() const { return info_; }
  StringView name() const { return StringView(name_); }
  // Reads the interrupt endpoint (card insertions and removals). Any thread; never blocks.
  void poll();
  bool has_notifications() const { return function_.interrupt_in != 0; }

  // One command and its answer (CCID 6.1/6.2): sent on bulk OUT, the answer of the same slot and sequence read from bulk IN (answers asking
  // for more time are waited through; `wait_ms` is how long the card may take). The answer's data goes to *data (appended).
  // scard::kSuccess with *reply filled (its command status may still say the command failed), or kReaderUnavailable / kCommError.
  [[nodiscard]] uint32_t command(uint8_t type, uint8_t slot, uint8_t p1, uint8_t p2, uint8_t p3, ConstByteView payload, CcidReply* reply, ByteBuffer* data);

 private:
  friend class CcidSlot;
  bool abort(uint8_t slot, uint8_t sequence);
  void read_strings();

  hardware::IUsbHostController& host_;
  uint32_t port_;
  CcidFunction function_;
  allocators::IAllocator& allocator_;
  uint32_t generation_;
  bool gone_ = false;
  kernel::Mutex mutex_;              // one command at a time on the pipes
  ByteView buffer_;                  // DMA memory of one message
  uint8_t sequence_ = 0;
  uint32_t slot_count_ = 0;
  UniquePointer<CcidSlot> slots_[kMaxSlots];
  ReaderInfo info_;
  char name_[96] = {};
};

}  // namespace smartcard
