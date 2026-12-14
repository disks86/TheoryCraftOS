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

#include "Hardware/Platform/Laptop/AcpiWmi.hpp"
#include "Hardware/Platform/Laptop/PlatformHotkeys.hpp"
#include "Kernel/Sync.hpp"

namespace hardware {

namespace {
constexpr uint32_t kEntryBytes = 20;
constexpr char kHexDigits[] = "0123456789ABCDEF";
}  // namespace

static_assert(wmi_guid("9DBB5994-A997-11DA-B012-B622A1EF5492").bytes[0] == 0x94 && wmi_guid("9DBB5994-A997-11DA-B012-B622A1EF5492").bytes[4] == 0x97 &&
              wmi_guid("9DBB5994-A997-11DA-B012-B622A1EF5492").bytes[8] == 0xB0 && wmi_guid("9DBB5994-A997-11DA-B012-B622A1EF5492").bytes[15] == 0x92);

uint32_t wmi_parse_wdg(ConstByteView wdg, acpi::Node* device, WmiBlock* out, uint32_t capacity) {
  uint32_t found = 0;
  for (uint64_t at = 0; wdg.size() >= kEntryBytes && at <= wdg.size() - kEntryBytes && found < capacity; at += kEntryBytes) {
    const ConstByteView entry = wdg.subview(at, kEntryBytes);
    WmiBlock& b = out[found++];
    b.device = device;
    for (uint32_t i = 0; i < 16; ++i) b.guid.bytes[i] = entry[i];
    b.object_id[0] = static_cast<char>(entry[16]);
    b.object_id[1] = static_cast<char>(entry[17]);
    b.notify_id = entry[16];
    b.instances = entry[18];
    b.flags = entry[19];
  }
  return found;
}

uint32_t AcpiWmi::scan() {
  count_ = 0;
  static const char* const kIds[] = {"PNP0C14"};
  // Every PNP0C14 device, not only the first: find_device() gives the first, so walk the namespace here the same way.
  constexpr uint32_t kMaxDepth = 32, kMaxVisits = 8192;
  acpi::Node* next[kMaxDepth];
  uint32_t depth = 1, visited = 0;
  next[0] = vm_.first_child(vm_.root());
  while (depth != 0 && visited < kMaxVisits && count_ < kMaxBlocks) {
    acpi::Node* c = next[depth - 1];
    if (!c) {
      --depth;
      continue;
    }
    next[depth - 1] = vm_.next_sibling(c);
    ++visited;
    if (vm_.is_device(c) && vm_.device_has_id(c, kIds[0]) && platform_acpi::present(vm_, c)) {
      kernel::ScopedRecursiveMutex guard(vm_.mutex());   // (the buffer is read before anything else evaluates)
      acpi::Value wdg;
      if (acpi::Node* node = platform_acpi::child(vm_, c, "_WDG"); node && vm_.evaluate(node, nullptr, 0, &wdg) && wdg.kind == acpi::ValueKind::Buffer && wdg.bytes)
        count_ += wmi_parse_wdg(ConstByteView(wdg.bytes, wdg.length), c, blocks_ + count_, kMaxBlocks - count_);
    }
    if (depth < kMaxDepth) {
      next[depth] = vm_.first_child(c);
      ++depth;
    }
  }
  return count_;
}

const WmiBlock* AcpiWmi::find(const WmiGuid& guid, uint8_t flags) const {
  for (uint32_t i = 0; i < count_; ++i)
    if (blocks_[i].guid == guid && (blocks_[i].flags & flags) == flags) return &blocks_[i];
  return nullptr;
}

bool AcpiWmi::call_method(const WmiBlock& block, uint32_t instance, uint32_t method_id, ConstByteView input, acpi::Value* result) {
  if (!(block.flags & WmiBlock::kMethod) || instance >= block.instances) [[unlikely]] return false;
  const char name[5] = {'W', 'M', block.object_id[0], block.object_id[1], 0};
  acpi::Node* method = platform_acpi::child(vm_, block.device, name);
  if (!method) [[unlikely]] return false;
  acpi::Value args[3];
  args[0].kind = acpi::ValueKind::Integer;
  args[0].integer = instance;
  args[1].kind = acpi::ValueKind::Integer;
  args[1].integer = method_id;
  uint32_t count = 2;
  uint8_t copy[kMaxMethodInput];   // (a private copy: the arguments are the method's to read)
  if (!input.empty()) {
    if (input.size() > sizeof copy) [[unlikely]] return false;
    (void)ByteView(copy, input.size()).copy_from(input);
    args[2].kind = (block.flags & WmiBlock::kString) ? acpi::ValueKind::String : acpi::ValueKind::Buffer;
    args[2].length = static_cast<uint32_t>(input.size());
    args[2].bytes = copy;
    count = 3;
  }
  return vm_.evaluate(method, args, count, result);
}

bool AcpiWmi::event_data(const WmiBlock& block, uint32_t value, acpi::Value* result) {
  acpi::Node* wed = platform_acpi::child(vm_, block.device, "_WED");
  if (!wed) [[unlikely]] return false;
  acpi::Value argument;
  argument.kind = acpi::ValueKind::Integer;
  argument.integer = value;
  return vm_.evaluate(wed, &argument, 1, result);
}

bool AcpiWmi::enable_event(const WmiBlock& block) {
  if (!(block.flags & WmiBlock::kEvent)) [[unlikely]] return false;
  const char name[5] = {'W', 'E', kHexDigits[block.notify_id >> 4], kHexDigits[block.notify_id & 0xF], 0};
  if (!platform_acpi::child(vm_, block.device, name)) return true;   // (most firmware has none: the event is always on)
  const uint64_t one = 1;
  return platform_acpi::execute(vm_, block.device, name, &one, 1);
}

}  // namespace hardware
