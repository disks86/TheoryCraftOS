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

#include "Hardware/Platform/Laptop/PlatformHotkeys.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::platform_acpi {

acpi::Node* child(acpi::AmlInterpreter& vm, acpi::Node* device, const char* name) {
  if (!device) [[unlikely]] return nullptr;
  acpi::Node* node = vm.find(name, device);
  return node && vm.parent(node) == device ? node : nullptr;
}

bool present(acpi::AmlInterpreter& vm, acpi::Node* device) {
  acpi::Node* sta = child(vm, device, "_STA");
  if (!sta) return true;
  uint64_t status = 0;
  if (!vm.evaluate_integer(sta, &status)) [[unlikely]] return false;
  return (status & 1) != 0;
}

acpi::Node* find_device(acpi::AmlInterpreter& vm, const char* const* ids, uint32_t id_count) {
  constexpr uint32_t kMaxDepth = 32, kMaxVisits = 8192;
  // Depth first, children in order: a device is checked before the ones below it, and the first sibling before the next. next[d] is the
  // node to look at on level d.
  acpi::Node* next[kMaxDepth];
  uint32_t depth = 1, visited = 0;
  next[0] = vm.first_child(vm.root());
  while (depth != 0 && visited < kMaxVisits) {
    acpi::Node* c = next[depth - 1];
    if (!c) {
      --depth;
      continue;
    }
    next[depth - 1] = vm.next_sibling(c);
    ++visited;
    if (vm.is_device(c)) {
      for (uint32_t i = 0; i < id_count; ++i)
        if (vm.device_has_id(c, ids[i]) && present(vm, c)) return c;
    }
    if (depth < kMaxDepth) {
      next[depth] = vm.first_child(c);
      ++depth;
    }
  }
  return nullptr;
}

namespace {
bool run(acpi::AmlInterpreter& vm, acpi::Node* device, const char* name, const uint64_t* args, uint32_t arg_count, acpi::Value* result) {
  if (arg_count > 2) [[unlikely]] return false;
  acpi::Node* node = child(vm, device, name);
  if (!node) return false;
  acpi::Value values[2];
  for (uint32_t i = 0; i < arg_count; ++i) {
    values[i].kind = acpi::ValueKind::Integer;
    values[i].integer = args[i];
  }
  return vm.evaluate(node, arg_count ? values : nullptr, arg_count, result);
}
}  // namespace

bool evaluate_integer(acpi::AmlInterpreter& vm, acpi::Node* device, const char* name, const uint64_t* args, uint32_t arg_count, uint64_t* out) {
  kernel::ScopedRecursiveMutex guard(vm.mutex());
  acpi::Value result;
  if (!run(vm, device, name, args, arg_count, &result)) return false;
  if (result.kind == acpi::ValueKind::Integer) {
    *out = result.integer;
    return true;
  }
  if (result.kind == acpi::ValueKind::Buffer && result.bytes && result.length != 0 && result.length <= 8) {   // (a short buffer counts, as in evaluate_integer())
    uint64_t v = 0;
    for (uint32_t i = 0; i < result.length; ++i) v |= uint64_t{result.bytes[i]} << (8 * i);
    *out = v;
    return true;
  }
  return false;
}

bool execute(acpi::AmlInterpreter& vm, acpi::Node* device, const char* name, const uint64_t* args, uint32_t arg_count) {
  kernel::ScopedRecursiveMutex guard(vm.mutex());
  acpi::Value ignored;
  return run(vm, device, name, args, arg_count, &ignored);
}

}  // namespace hardware::platform_acpi
