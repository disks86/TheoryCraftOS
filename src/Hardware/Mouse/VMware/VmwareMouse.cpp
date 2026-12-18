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

#include "Hardware/Mouse/VMware/VmwareMouse.hpp"
#include "Hardware/Mouse/VMware/VmwarePacket.hpp"
#include "Hardware/VMware/Backdoor.hpp"

namespace hardware {

namespace {
constexpr uint32_t kCommandEnable = 0x45414552, kCommandDisable = 0x000000F5, kCommandRequestAbsolute = 0x53424152;
constexpr uint32_t kVersionId = 0x3442554A;
constexpr uint32_t kStatusError = 0xFFFF0000u;

void command(uint32_t what) {
  BackdoorRegisters r;
  r.ebx = what;
  r.ecx = Backdoor::kCommandAbsPointerCommand;
  Backdoor::call(r);
}
uint32_t status() {
  BackdoorRegisters r;
  r.ecx = Backdoor::kCommandAbsPointerStatus;
  Backdoor::call(r);
  return r.eax;
}
}  // namespace

bool VmwareMouse::initialize() {
  if (!Backdoor::present()) return false;
  command(kCommandEnable);
  if (status() == kStatusError) return false;
  // (the enable command also queues the interface's version, read next)
  BackdoorRegisters r;
  r.ebx = 1;
  r.ecx = Backdoor::kCommandAbsPointerData;
  Backdoor::call(r);
  if (r.eax != kVersionId) {
    command(kCommandDisable);
    return false;
  }
  command(kCommandRequestAbsolute);
  enabled_ = true;
  return true;
}

void VmwareMouse::shutdown() {
  if (!enabled_) return;
  enabled_ = false;
  command(kCommandDisable);
}

void VmwareMouse::fetch() {
  if (!enabled_) return;
  // The PS/2 mouse sends a packet for each report as well: its movement, buttons and wheel arrive through the backdoor and are thrown away, but the
  // backdoor has no sideways wheel, so a wheel that tilts (an IntelliMouse Explorer packet) is taken from there.
  int32_t sideways = 0;
  MouseEvent ps2;
  while (ps2_.poll(&ps2)) sideways += ps2.wheel_x;
  for (int n = 0; n < 16; ++n) {
    const uint32_t s = status();
    if (s == kStatusError) [[unlikely]] return;
    const uint32_t queued = s & 0xFFFF;
    if (queued < 4) break;
    if (queued % 4 != 0) [[unlikely]] {   // (out of step, as after a version word: what is queued is read one word at a time and dropped)
      for (uint32_t w = 0; w < queued; ++w) {
        BackdoorRegisters r;
        r.ebx = 1;
        r.ecx = Backdoor::kCommandAbsPointerData;
        Backdoor::call(r);
      }
      continue;
    }
    BackdoorRegisters r;
    r.ebx = 4;
    r.ecx = Backdoor::kCommandAbsPointerData;
    Backdoor::call(r);   // eax: buttons and flags, ebx/ecx: x and y, edx: wheel
    const MouseEvent m = vmware_decode_packet(r.eax, r.ebx, r.ecx, r.edx, sideways);
    sideways = 0;
    buttons_ = m.buttons;
    push(m);
  }
  if (sideways != 0) {   // (the host sent nothing through the backdoor with it: the tilt alone, with the buttons as they are)
    MouseEvent m{};
    m.buttons = buttons_;
    m.wheel_x = sideways;
    push(m);
  }
}

}  // namespace hardware
