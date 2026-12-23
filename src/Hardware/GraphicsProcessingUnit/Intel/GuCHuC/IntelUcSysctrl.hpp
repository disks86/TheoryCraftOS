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

// The system controller mailbox of Crescent Island (docs/Hardware/Intel/GuCHuC.GscServices.md 4) and the HECI firmware-status bits the GSC
// services read (5).
//
// The system controller is a separate firmware-managed controller on Xe3P discrete parts (never in a virtual function). The driver routes
// its 4 KiB window into BAR 0 (SG_REMAP_INDEX1), then exchanges messages of up to 64 frames of 16 bytes through MB_CTRL and MB_DATA0..3.
// On top: the core group's application status, the GFSP group's RAS commands with their exact reply lengths, the "get pending event" loop
// the controller's interrupt (GFX_MSTR_IRQ bit 11) asks for, and xe's recovery policy over the SoC error records.
//
// The register space is BAR 0 of the device (offsets 0x280000 and up are absolute).
//
// Threads: every exchange takes one mutex (the mailbox holds one message at a time).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_uc {

// --- Access (4.1)
inline constexpr uint32_t kSocRemapperBase = 0x280000;
inline constexpr uint32_t kSgRemapIndex1 = kSocRemapperBase + 0x08;
inline constexpr uint32_t kSgRemapSysctrlShift = 16, kSgRemapSysctrlMask = 0xFFu << 16, kSgRemapSysctrlIndex = 3;
inline constexpr uint32_t kSysctrlBase = kSocRemapperBase + 0xDB000;
inline constexpr uint32_t kSysctrlMbCtrl = kSysctrlBase + 0x10, kSysctrlMbData0 = kSysctrlBase + 0x14;
inline constexpr uint32_t kMbCtrlRunBusy = 1u << 31, kMbCtrlIrq = 1u << 30, kMbCtrlResponseReady = 1u << 29, kMbCtrlPhase = 1u << 24;
inline constexpr uint32_t kMbCtrlFrameShift = 16, kMbCtrlLastFrameShift = 8, kMbCtrlFrameMask = 0x3F, kMbCtrlCommand = 5;
inline constexpr uint32_t kGfxMstrIrq = 0x190010, kGfxMstrIrqSysctrl = 1u << 11;

// --- Messages (4.2)
inline constexpr uint32_t kSysctrlFrameBytes = 16, kSysctrlMaxFrames = 64;
inline constexpr uint32_t kSysctrlMaxMessageBytes = kSysctrlFrameBytes * kSysctrlMaxFrames;   // header included
inline constexpr uint32_t kSysctrlHeaderBytes = 4;
inline constexpr uint64_t kSysctrlTimeoutUs = 500'000, kSysctrlPollUs = 10;
constexpr uint32_t uc_sysctrl_request_header(uint8_t group, uint8_t command) { return uint32_t{group} | uint32_t{command & 0x7Fu} << 8; }

// --- Commands (4.3)
inline constexpr uint8_t kSysctrlGroupCore = 0xFF, kSysctrlGroupGfsp = 0x01;
inline constexpr uint8_t kSysctrlCmdAppStatus = 0x05;
inline constexpr uint8_t kSysctrlAppOcode = 0x0C, kSysctrlAppDiagnostics = 0x0D;
inline constexpr uint32_t kSysctrlAppValid = 1u << 0, kSysctrlAppBooted = 1u << 1, kSysctrlAppInitialised = 1u << 2;
inline constexpr uint8_t kRasGetSocError = 0x01, kRasGetCounter = 0x03, kRasClearCounter = 0x04, kRasGetThreshold = 0x05,
                         kRasSetThreshold = 0x06, kRasGetPendingEvent = 0x07, kRasGetHealth = 0x0B, kRasSetHealth = 0x0C;
inline constexpr uint32_t kSysctrlMaxEventsPerInterrupt = 16, kRasMaxErrorRounds = 16;

// --- RAS payloads (4.4)
inline constexpr uint32_t kRasErrorClassBytes = 12, kRasErrorRecordBytes = 88, kRasMaxRecords = 3;
inline constexpr uint32_t kRasSocErrorReplyBytes = 266, kRasCounterReplyBytes = 256, kRasClearReplyBytes = 40, kRasThresholdReplyBytes = 32,
                          kRasSetThresholdReplyBytes = 32, kRasGetHealthReplyBytes = 4, kRasSetHealthReplyBytes = 16,
                          kRasPendingEventReplyBytes = 256;
inline constexpr uint32_t kRasEventThresholdCrossed = 1, kRasMaxEventCounters = 16;

enum class UcRasSeverity : uint8_t { NotSupported = 0, Correctable = 1, Uncorrectable = 2, Informational = 3 };
enum class UcRasComponent : uint8_t { NotSupported = 0, DeviceMemory = 1, CoreCompute = 2, Reserved = 3, Pcie = 4, Fabric = 5, SocInternal = 6 };
enum class UcRasHealth : uint8_t { Ok = 0, Warning = 1, Critical = 2 };

struct UcRasErrorClass {
  UcRasSeverity severity = UcRasSeverity::NotSupported;
  UcRasComponent component = UcRasComponent::NotSupported;
  uint8_t tile = 0;
  uint32_t instance = 0, cause = 0;
};
void uc_ras_write_class(ByteWriter& out, const UcRasErrorClass& error_class);
// False when the bytes run out, or (validate) the severity is not 1..3 or the component not 1..6.
[[nodiscard]] bool uc_ras_read_class(ByteReader& in, bool validate, UcRasErrorClass* out);

struct UcRasCounter {
  UcRasErrorClass error_class;
  uint32_t value = 0, threshold = 0;
  uint64_t timestamp = 0;
};
struct UcRasRecord {
  uint32_t value = 0;
  UcRasErrorClass error_class;
  uint64_t timestamp = 0;
  uint32_t details[16] = {};
};
struct UcRasSocErrors {
  uint8_t count = 0;         // records returned (at most 3)
  bool more_pending = false;
  UcRasRecord records[kRasMaxRecords];
};
// The 266-byte "get SoC error" reply. False on a wrong length, a count above 3 or an invalid class in a returned record.
[[nodiscard]] bool uc_ras_parse_soc_errors(ConstByteView reply, UcRasSocErrors* out);

struct UcSysctrlEvent {
  uint32_t still_pending = 0, type = 0;
  uint64_t timestamp = 0;
  bool extended = false;
  // Type 1 (threshold crossed): the counters that crossed.
  uint32_t counters = 0;
  UcRasErrorClass classes[kRasMaxEventCounters];
};
// The 256-byte "get pending event" reply. False on a wrong length, or a threshold event with 0 or more than 16 counters or a bad class.
[[nodiscard]] bool uc_sysctrl_parse_event(ConstByteView reply, UcSysctrlEvent* out);

// What the recovery policy asks for, weakest first (4.4, last part).
enum class UcRasAction : uint8_t {
  None,            // logged or already handled (by an engine reset in the GuC)
  Reset,           // a device reset
  Wedge,           // wedged until a cold reset (IEH power-management-unit error)
  Survivability,   // the CSC firmware is broken: survivability mode and disconnect, only a flash update recovers
};
UcRasAction uc_ras_record_action(const UcRasRecord& record);

enum class UcSysctrlStatus : uint8_t {
  Ok,
  NotSupported,   // no system controller on this device (or a VF)
  NotMapped,      // map() was not called
  TooLarge,       // the request does not fit 64 frames
  BusyTimeout,    // run/busy did not clear within 500 ms
  ResponseTimeout,// "response ready" not set within 500 ms
  BadFrame,       // frame index or count out of order or range
  BadResponse,    // not a response, other group or command
  Result,         // the controller's result byte is not 0 (last_result())
  BadLength,      // the reply is not the length the command has
  BadPayload,     // a field of the reply is out of range
  CommandStatus,  // the RAS status field is not 0 (last_ras_status())
};
const char* uc_sysctrl_status_name(UcSysctrlStatus status);

bool uc_has_sysctrl(const UcPlatform& platform);

class UcSysctrl {
 public:
  UcSysctrl(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const UcPlatform& platform);
  UcSysctrl(const UcSysctrl&) = delete;
  UcSysctrl& operator=(const UcSysctrl&) = delete;

  // 4.1 step 1, at probe and after every resume; unmap() before suspend or removal.
  [[nodiscard]] UcSysctrlStatus map();
  void unmap();

  // 4.2: one message. `data` follows the request header; the reply's data (after its header) goes to `reply`, and `reply_bytes` gets its
  // length: what the controller sent, capped at `reply.size()` (further frames are read and dropped).
  [[nodiscard]] UcSysctrlStatus exchange(uint8_t group, uint8_t command, ConstByteView data, ByteView reply, uint32_t* reply_bytes);

  // 4.3 core group.
  [[nodiscard]] UcSysctrlStatus application_status(uint8_t application, uint32_t* flags);
  // 4.4 GFSP group. The request classes carry only severity and component.
  [[nodiscard]] UcSysctrlStatus get_soc_errors(UcRasSocErrors* out);
  [[nodiscard]] UcSysctrlStatus get_counter(UcRasSeverity severity, UcRasComponent component, UcRasCounter* out);
  [[nodiscard]] UcSysctrlStatus clear_counter(UcRasSeverity severity, UcRasComponent component, uint64_t* timestamp);
  [[nodiscard]] UcSysctrlStatus get_threshold(UcRasSeverity severity, UcRasComponent component, uint32_t* threshold);
  [[nodiscard]] UcSysctrlStatus set_threshold(UcRasSeverity severity, UcRasComponent component, uint32_t threshold, uint32_t* applied);
  [[nodiscard]] UcSysctrlStatus get_health(UcRasHealth* health);
  [[nodiscard]] UcSysctrlStatus set_health(UcRasHealth health, UcRasHealth* resulting);
  // "Get pending event" for the PCI function and MSI-X vector (0 without MSI-X).
  [[nodiscard]] UcSysctrlStatus get_pending_event(uint32_t msix_vector, uint8_t function, UcSysctrlEvent* out);

  // The interrupt (GFX_MSTR_IRQ bit 11): "get pending event" until none is pending, at most 16. `events` gets them (as many as fit);
  // `handled` gets the count.
  [[nodiscard]] UcSysctrlStatus drain_events(uint32_t msix_vector, uint8_t function, ArrayView<UcSysctrlEvent> events, uint32_t* handled);
  // xe's recovery policy: "get SoC error" while "more errors pending" (at most 16 rounds), the strongest action over every record. A failed
  // or malformed reply, or more than 16 rounds, asks for a reset.
  UcRasAction process_errors();

  uint8_t last_result();
  uint32_t last_ras_status();

 private:
  [[nodiscard]] UcSysctrlStatus exchange_locked(uint8_t group, uint8_t command, ConstByteView data, ByteView reply, uint32_t* reply_bytes);
  [[nodiscard]] UcSysctrlStatus ras_call(uint8_t command, ConstByteView data, uint32_t expected, ConstByteView* reply);
  [[nodiscard]] bool wait_ctrl(uint32_t mask, uint32_t value);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  const bool present_;
  kernel::Mutex mutex_;
  bool mapped_ = false;
  uint8_t last_result_ = 0;
  uint32_t last_ras_status_ = 0;
  uint8_t message_[kSysctrlMaxMessageBytes] = {};
  uint8_t response_[kSysctrlMaxMessageBytes] = {};
  uint8_t reply_[kSysctrlMaxMessageBytes] = {};
};

// --- HECI firmware-status bits (5). `heci_base` is a HECI block (UcHeciBases).
inline constexpr uint32_t kHeciFwsts1D0i3Supported = 1u << 31;
inline constexpr uint32_t kHeciFwsts2NvmAccessMode = 1u << 3, kHeciFwsts2PowerGatingBlock = 1u << 7;
inline constexpr uint32_t kHeciFwsts5BootTypeMask = 0x3, kHeciBootTypePxp = 3;
// Discrete parts (DG1, DG2, Battlemage, PVC), HECI2's FWSTS2 bit 3: 0 means the flash write protection is overridden. False (and `writable`
// untouched) where there is no HECI2.
[[nodiscard]] bool uc_heci_nvm_writable(driver::IRegisterSpace& regs, const UcPlatform& platform, bool* writable);
bool uc_heci_power_gating_blocked(driver::IRegisterSpace& regs, uint32_t heci_base);
bool uc_heci_d0i3_supported(driver::IRegisterSpace& regs, uint32_t heci_base);
uint32_t uc_heci_boot_type(driver::IRegisterSpace& regs, uint32_t heci_base);
bool uc_heci_pxp_mode(driver::IRegisterSpace& regs, uint32_t heci_base);

}  // namespace hardware::intel_uc
