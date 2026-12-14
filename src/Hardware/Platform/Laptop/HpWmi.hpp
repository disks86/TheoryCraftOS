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

// HP's hotkeys through ACPI-WMI (Pavilion, Envy, Spectre, EliteBook, ProBook, OMEN, Victus), as Linux's drivers/platform/x86/hp/hp-wmi.c.
//
// The BIOS interface is method block 5FB7F034-2C63-45E9-BE91-3D44E2C707E4, instance 0. Its input is {u32 signature 0x55434553 ("SECU"),
// u32 command (1 read, 2 write), u32 command type (the query), u32 data size, data padded to at least 128 bytes}; the method id encodes how
// much output is wanted (1 none, 2 up to 4 bytes, 3 up to 128, 4 up to 1024, 5 up to 4096). The output is a buffer {u32 signature,
// u32 return code (0 success, 2 bad signature, 3 unknown command, 4 unknown command type, 5 bad parameters), data}.
//
// Events come on block 95F24279-4D7B-4334-9387-ACCDC67EF61C: _WED gives 8 bytes {u32 event id, u32 data} or 16 bytes {u32 event id, u32,
// u32 data, u32}. Event 4 (bezel button) means "read the key with query 0x0C"; event 0x1D (the OMEN key) carries the key in its data, or
// means the same query when the data is 0. BIOSes from 2008 that are not 2009 or later need write 0x6E to query 9 before they send hotkeys.
//
// Reported: brightness up / down (0x02 / 0x03) and the microphone mute (0x270). The rest of hp_wmi_keymap (launcher, help, rotation,
// touchpad and keyboard-light keys) has no use here; the dock, wireless and camera-shutter events are left to other drivers.
#pragma once
#include <stdint.h>
#include "Hardware/Acpi/AcpiEvents.hpp"
#include "Hardware/Platform/Laptop/AcpiWmi.hpp"
#include "Hardware/Platform/Laptop/PlatformHotkeys.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// The key of a hotkey query result; 0 for one that is not reported.
uint8_t hp_wmi_key(uint32_t code);
// Parses _WED's buffer into the event id and data. False for a length other than 8 or 16.
[[nodiscard]] bool hp_wmi_parse_event(ConstByteView data, uint32_t* event_id, uint32_t* event_data);

class HpWmiHotkeys final : public IAcpiNotifyListener {
 public:
  static constexpr uint32_t kSignature = 0x55434553;
  static constexpr uint32_t kRead = 1, kWrite = 2;
  static constexpr uint32_t kQueryHardware = 0x04, kQueryBios = 0x09, kQueryFeature = 0x0B, kQueryHotkey = 0x0C, kQueryFeature2 = 0x0D;
  static constexpr uint32_t kEventBezelButton = 0x04, kEventOmenKey = 0x1D;
  static constexpr int32_t kReturnUnknownCommand = 3, kReturnUnknownCommandType = 4;
  static constexpr int32_t kErrorInvalid = -22, kErrorNoDevice = -6;   // (hp_wmi_perform_query()'s own failures: -EINVAL, -ENXIO)

  HpWmiHotkeys(AcpiWmi& wmi, PlatformKeySink sink, void* context, bool brightness) : wmi_(wmi), sink_(sink), context_(context), brightness_(brightness) {}

  // Finds the event block (and the BIOS block, needed for the hotkey query), and enables the hotkeys on a 2008 BIOS. False without the event block.
  [[nodiscard]] bool initialize();
  void on_notify(acpi::Node* device, uint32_t value) override;

  // hp_wmi_perform_query(): 0 on success, the BIOS's return code (positive), or a negative error. `output` (outsize bytes) gets the data,
  // zero-padded when the BIOS gave less. `insize` bytes of `input` are sent.
  [[nodiscard]] int32_t query(uint32_t query, uint32_t command, ConstByteView input, ByteView output);
  // hp_wmi_read_int(): the 4-byte value of a read query, or a negative error / positive return code in *error.
  [[nodiscard]] bool read_int(uint32_t query, int32_t* value);
  bool zero_insize_support() const { return zero_insize_; }

 private:
  int32_t bios_later(uint32_t query, uint32_t outsize);   // hp_wmi_bios_2008_later / 2009_later: 1, 0 (unknown command type) or -ENXIO
  void report(uint32_t code);

  AcpiWmi& wmi_;
  PlatformKeySink sink_;
  void* context_;
  bool brightness_;
  const WmiBlock* event_ = nullptr;
  const WmiBlock* bios_ = nullptr;
  bool zero_insize_ = false;
};

}  // namespace hardware
