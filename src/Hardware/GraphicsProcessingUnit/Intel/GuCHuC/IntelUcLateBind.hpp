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

// Late binding on discrete Xe2 cards (docs/Hardware/Intel/GuCHuC.GscServices.md 3): board-specific firmware pieces (fan control) that the
// driver hands to the card's CSC at every boot and resume. The file is found by the card's PCI ids, checked (a flash partition table with an
// "LTES" entry whose CPD manifest "LTES.man" carries the version), and pushed through the mei late-binding interface: version 1 as one MKHI
// message, version 2 in chunks to the dedicated late-binding client.
//
// The pcode mailbox (the fan count) and the mei client of the CSC belong to other code: IUcPcodeMailbox (the family unit, integration
// request R10) and IUcLateBindMei (the mei component, integration request R11).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_uc {

// --- The file (3.1)
inline constexpr uint32_t kFptMarker = 0x54504624;   // "$FPT"
inline constexpr uint32_t kFptHeaderBytes = 32, kFptEntryBytes = 32;
inline constexpr uint32_t kLateBindMaxFileBytes = 4096;
inline constexpr uint32_t kPcodeFanSpeedControl = 0x7D, kPcodeFanReadCount = 4;

enum class UcLateBindType : uint32_t { FanControl = 1, Ocode = 3 };

struct UcLateBindName {
  char text[64] = {};
  uint32_t length = 0;
  StringView view() const { return StringView(text, length); }
};
// "xe/fan_control_8086_<device>_<subsystem vendor>_<subsystem device>.bin", four lower-case hexadecimal digits each. Only fan control has a
// file name in the reference driver: false for any other type.
[[nodiscard]] bool uc_late_bind_file_name(UcLateBindType type, uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device,
                                          UcLateBindName* out);

struct UcLateBindImage {
  UcVersion version;              // LTES.man fw_version: major.minor.hotfix.build
  uint32_t ltes_offset = 0, ltes_size = 0;
};
// The flash partition table checks of 3.1 step 4. Errors: Truncated (a header, table or entry beyond the file), BadLayout (marker or header
// length), MissingPartition (no "LTES" entry), and the CPD and manifest errors of UcCpd / uc_parse_manifest.
[[nodiscard]] UcImageError uc_parse_late_bind(ConstByteView file, UcLateBindImage* out);

// --- The push (3.2)
inline constexpr uint8_t kMkhiGroupLateBind = 0x30, kMkhiCommandLateBind = 0x12, kMkhiReplyLateBind = 0x92;
inline constexpr uint32_t kLateBind1RequestHeaderBytes = 24, kLateBind1ReplyBytes = 20;
inline constexpr uint32_t kLateBind2Command = 1;
inline constexpr uint8_t kLateBind2FlagResponse = 1u << 0;
inline constexpr uint32_t kLateBind2RequestHeaderBytes = 28, kLateBind2ReplyHeaderBytes = 12, kLateBind2ReplyBytes = 24;
inline constexpr uint32_t kLateBindFlagPersistent = 1u << 0, kLateBindFlagFirstChunk = 1u << 1, kLateBindFlagLastChunk = 1u << 2;
inline constexpr uint64_t kLateBindIoTimeoutUs = 3'000'000;
inline constexpr uint64_t kLateBindBindTimeoutUs = 20'000'000, kLateBindBindPollUs = 100'000;
inline constexpr uint32_t kLateBindBusyAttempts = 30;
inline constexpr uint64_t kLateBindBusyDelayUs = 200'000;

// Firmware status codes (3.2).
inline constexpr uint32_t kLateBindStatusSuccess = 0, kLateBindStatusInvalidCommand = 20, kLateBindStatusInvalidHeciHeader = 21;
const char* uc_late_bind_status_name(uint32_t status);

// Message builders and reply checks, for the push and its tests. A reply check returns false when the reply is not the answer to the request
// (length, group, command, response flag); `status` then is untouched.
[[nodiscard]] bool uc_late_bind_write_v1(ByteWriter& out, UcLateBindType type, uint32_t flags, ConstByteView payload);
[[nodiscard]] bool uc_late_bind_write_v2(ByteWriter& out, UcLateBindType type, uint32_t flags, uint32_t total_size, ConstByteView chunk);
// v1: a reply with a non-zero MKHI result may be the 4-byte header alone; `mkhi_result` gets it. `status` is the firmware status.
[[nodiscard]] bool uc_late_bind_read_v1(ConstByteView reply, uint8_t* mkhi_result, uint32_t* status);
// v2: a failure reply may be the 12-byte header alone.
[[nodiscard]] bool uc_late_bind_read_v2(ConstByteView reply, uint32_t* status);

enum class UcMeiResult : uint8_t { Ok, Busy, Timeout, Error };
enum class UcMeiClient : uint8_t { Mkhi, LateBinding };

// The CSC's mei late-binding component (integration request R11).
class IUcLateBindMei {
 public:
  virtual bool bound() = 0;
  // Whether the CSC exposes the dedicated late-binding client (version 2).
  virtual bool has_client(UcMeiClient client) = 0;
  // The largest message the client takes.
  virtual uint32_t mtu(UcMeiClient client) = 0;
  [[nodiscard]] virtual UcMeiResult send(UcMeiClient client, ConstByteView message, uint64_t timeout_us) = 0;
  [[nodiscard]] virtual UcMeiResult receive(UcMeiClient client, ByteView buffer, uint32_t* received, uint64_t timeout_us) = 0;

 protected:
  ~IUcLateBindMei() = default;
};

// The power controller's mailbox (integration request R10): one read command.
class IUcPcodeMailbox {
 public:
  [[nodiscard]] virtual bool read(uint32_t command, uint32_t param1, uint32_t param2, uint32_t* value) = 0;

 protected:
  ~IUcPcodeMailbox() = default;
};

enum class UcLateBindStatus : uint8_t {
  Ok,
  NotApplicable,    // no fans (or the fan count could not be read), or not a discrete Xe2 card
  NoFile,           // the file is not installed (normal)
  TooLarge,         // over 4 KiB
  BadImage,         // the FPT/CPD checks failed (image_error())
  OutOfMemory,
  NotLoaded,        // push() without a loaded file, or after a failure this boot
  Unavailable,      // the mei component did not appear within 20 s
  Busy,             // still busy after 30 attempts
  TransportError,   // send or receive failed or timed out
  BadReply,         // the reply is not an answer to the request
  FirmwareStatus,   // the firmware answered with a non-zero status or MKHI result (firmware_status())
  MtuTooSmall,      // the client cannot take one header plus one byte
};
const char* uc_late_bind_status_name(UcLateBindStatus status);

class UcLateBind {
 public:
  explicit UcLateBind(allocators::IAllocator& allocator);
  UcLateBind(const UcLateBind&) = delete;
  UcLateBind& operator=(const UcLateBind&) = delete;

  // 3.1: fan count, file name, read, checks. The payload is kept for every later push().
  [[nodiscard]] UcLateBindStatus load_fan_control(driver::IFirmwareSource& source, IUcPcodeMailbox& pcode, uint16_t device, uint16_t subsystem_vendor,
                                                  uint16_t subsystem_device);
  // 3.2, at boot and after every resume: waits for the mei component, then pushes, retrying "busy". Any other failure ends pushing for
  // this boot (NotLoaded from later calls until load_fan_control() again).
  [[nodiscard]] UcLateBindStatus push(IUcLateBindMei& mei, driver::ITimeSource& time);

  bool loaded() const { return payload_.size() != 0; }
  UcVersion version() const { return image_.version; }
  UcImageError image_error() const { return image_error_; }
  uint32_t firmware_status() const { return firmware_status_; }
  uint32_t fan_count() const { return fans_; }

 private:
  [[nodiscard]] UcLateBindStatus push_once(IUcLateBindMei& mei);
  [[nodiscard]] UcLateBindStatus push_v1(IUcLateBindMei& mei);
  [[nodiscard]] UcLateBindStatus push_v2(IUcLateBindMei& mei);
  [[nodiscard]] UcLateBindStatus exchange(IUcLateBindMei& mei, UcMeiClient client, ConstByteView request, uint32_t* received);

  kernel::Mutex mutex_;
  ByteBuffer payload_;
  ByteBuffer message_;
  ByteBuffer reply_;
  UcLateBindImage image_;
  UcLateBindType type_ = UcLateBindType::FanControl;
  uint32_t flags_ = 0;   // the persistent bit stays clear: the payload is pushed again after every boot and resume
  UcImageError image_error_ = UcImageError::None;
  uint32_t firmware_status_ = 0;
  uint32_t fans_ = 0;
  bool failed_ = false;
};

}  // namespace hardware::intel_uc
