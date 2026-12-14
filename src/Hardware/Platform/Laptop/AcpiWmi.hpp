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

// ACPI-WMI (Microsoft's "Windows Instrumentation: WMI ACPI" mapping, Linux drivers/platform/wmi.c): how laptop makers expose their hotkeys and
// settings. A Device with _HID PNP0C14 has a _WDG buffer of 20-byte entries: a GUID, two bytes (the object id "AA" of a method or data block,
// or for an event block the Notify value and a reserved byte), the instance count and flags (1 expensive, 2 method, 4 string, 8 event).
//
// - A method block AA is called as WMAA(instance, method id, input): the input a Buffer (a String when the block has the string flag).
// - An event block arrives as Notify(device, notify id); its data is what _WED(notify id) returns. Before the first event its WExx(1) (xx the
//   notify id in hexadecimal) is run when the device has one, as wmi.c does when a driver takes the event.
//
// Everything is read through the interpreter and checked: a _WDG that is not a Buffer gives no blocks, a partial entry at its end is ignored,
// and at most kMaxBlocks blocks are kept.
#pragma once
#include <stdint.h>
#include "Hardware/Acpi/AmlInterpreter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// A GUID as _WDG holds it: the first three fields little endian, the last two as written.
struct WmiGuid {
  uint8_t bytes[16] = {};
  constexpr bool operator==(const WmiGuid& other) const {
    for (uint32_t i = 0; i < 16; ++i)
      if (bytes[i] != other.bytes[i]) return false;
    return true;
  }
};

namespace wmi_detail {
constexpr uint8_t hex(char c) {
  return c >= '0' && c <= '9' ? static_cast<uint8_t>(c - '0') : c >= 'a' && c <= 'f' ? static_cast<uint8_t>(c - 'a' + 10) : static_cast<uint8_t>(c - 'A' + 10);
}
constexpr uint8_t byte_at(const char* text, uint32_t at) { return static_cast<uint8_t>(hex(text[at]) << 4 | hex(text[at + 1])); }
}  // namespace wmi_detail

// "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX" as it lies in _WDG. (Used on constants: a malformed string is a compile-time mistake.)
constexpr WmiGuid wmi_guid(const char (&text)[37]) {
  WmiGuid g;
  constexpr uint8_t order[16] = {6, 4, 2, 0, 11, 9, 16, 14, 19, 21, 24, 26, 28, 30, 32, 34};   // where byte i of the binary form is in the text
  for (uint32_t i = 0; i < 16; ++i) g.bytes[i] = wmi_detail::byte_at(text, order[i]);
  return g;
}

struct WmiBlock {
  static constexpr uint8_t kExpensive = 0x01, kMethod = 0x02, kString = 0x04, kEvent = 0x08;
  acpi::Node* device = nullptr;   // the PNP0C14 device
  WmiGuid guid;
  char object_id[2] = {};         // a method or data block's "AA"
  uint8_t notify_id = 0;          // an event block's Notify value (the first object id byte)
  uint8_t instances = 0;
  uint8_t flags = 0;
};

// The _WDG entries of every PNP0C14 device, parsed from the bytes of one _WDG buffer into `out`. Returns how many fitted.
uint32_t wmi_parse_wdg(ConstByteView wdg, acpi::Node* device, WmiBlock* out, uint32_t capacity);

class AcpiWmi {
 public:
  static constexpr uint32_t kMaxBlocks = 64;
  static constexpr uint32_t kMaxMethodInput = 512;   // the largest input buffer call_method() passes (HP's is 16 + 128 bytes)

  explicit AcpiWmi(acpi::AmlInterpreter& vm) : vm_(vm) {}
  acpi::AmlInterpreter& interpreter() { return vm_; }

  // Reads the _WDG of every PNP0C14 device. Returns the number of blocks found.
  uint32_t scan();
  uint32_t block_count() const { return count_; }
  const WmiBlock& block(uint32_t index) const { return ArrayView<const WmiBlock>(blocks_, count_)[index]; }
  // The first block with this GUID (and, if `flags` is not 0, all of those flags), or nullptr.
  const WmiBlock* find(const WmiGuid& guid, uint8_t flags = 0) const;

  // WMxx(instance, method_id, input) of a method block. The caller holds the interpreter's lock and reads `result` before the next evaluation.
  // False if the block is not a method block, the instance is past its count, the input is over kMaxMethodInput, the method is missing
  // or faulted.
  [[nodiscard]] bool call_method(const WmiBlock& block, uint32_t instance, uint32_t method_id, ConstByteView input, acpi::Value* result);
  // _WED(notify id) of an event block's device (the caller holds the lock and reads `result` before the next evaluation), with `value` passed
  // in place of the block's own id when the caller wants another (ASUS's event queue reads _WED(0xFF)).
  [[nodiscard]] bool event_data(const WmiBlock& block, acpi::Value* result) { return event_data(block, block.notify_id, result); }
  [[nodiscard]] bool event_data(const WmiBlock& block, uint32_t value, acpi::Value* result);
  // WExx(1) for an event block, when the device has that method (wmi_method_enable()). True when there is none to run, too.
  bool enable_event(const WmiBlock& block);
  // Is this notification the block's event?
  static bool is_event(const WmiBlock& block, const acpi::Node* device, uint32_t value) {
    return (block.flags & WmiBlock::kEvent) && block.device == device && block.notify_id == value;
  }

 private:
  acpi::AmlInterpreter& vm_;
  WmiBlock blocks_[kMaxBlocks];
  uint32_t count_ = 0;
};

}  // namespace hardware
