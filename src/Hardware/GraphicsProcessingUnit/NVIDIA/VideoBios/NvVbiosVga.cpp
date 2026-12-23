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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosChip.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

constexpr uint16_t kNv11 = 0x11;

// The two pre-NV50 port blocks: PCIO holds CRTC (colour and mono), attribute and input status; PVIO misc, sequencer and graphics.
enum class PortBlock : uint8_t { None, Pcio, Pvio };
PortBlock block_of(uint16_t port) {
  switch (port) {
    case 0x3b4: case 0x3b5: case 0x3ba: case 0x3d4: case 0x3d5: case 0x3da: case 0x3c0: case 0x3c1: return PortBlock::Pcio;
    case 0x3c2: case 0x3cc: case 0x3c4: case 0x3c5: case 0x3ce: case 0x3cf: return PortBlock::Pvio;
    default: return PortBlock::None;
  }
}

}  // namespace

bool NvVbiosVga::port_address(uint16_t port, int head, uint32_t* address) const {
  if (port < 0x3b0 || port > 0x3df) [[unlikely]] return false;
  // A head-less access (the boot scripts) uses head 0: the reference's negative head offset is a bug (InitOpcodes section 1).
  const uint32_t h = head > 0 ? 1u : 0u;
  if (!chip_is_pre_nv50(chipset_)) {
    *address = kVgaPcioBase + port;
    return true;
  }
  switch (block_of(port)) {
    case PortBlock::Pcio: *address = kVgaPcioBase + h * kVgaHeadStride + port; return true;
    case PortBlock::Pvio: *address = kVgaPvioBase + (chipset_ >= 0x40 ? h : 0u) * kVgaHeadStride + port; return true;
    case PortBlock::None: break;
  }
  return false;
}

bool NvVbiosVga::read_port(uint16_t port, int head, uint8_t* value) {
  uint32_t address = 0;
  if (!port_address(port, head, &address)) [[unlikely]] return false;
  *value = bar0_.read8(address);
  return true;
}

bool NvVbiosVga::write_port(uint16_t port, int head, uint8_t value) {
  uint32_t address = 0;
  if (!port_address(port, head, &address)) [[unlikely]] return false;
  bar0_.write8(address, value);
  return true;
}

bool NvVbiosVga::read_indexed(uint16_t port, uint8_t index, int head, uint8_t* value) {
  uint32_t index_address = 0, data_address = 0;
  if (!port_address(port, head, &index_address) || !port_address(static_cast<uint16_t>(port + 1), head, &data_address)) [[unlikely]] {
    return false;
  }
  bar0_.write8(index_address, index);
  *value = bar0_.read8(data_address);
  return true;
}

bool NvVbiosVga::write_indexed(uint16_t port, uint8_t index, int head, uint8_t value) {
  uint32_t index_address = 0, data_address = 0;
  if (!port_address(port, head, &index_address) || !port_address(static_cast<uint16_t>(port + 1), head, &data_address)) [[unlikely]] {
    return false;
  }
  bar0_.write8(index_address, index);
  bar0_.write8(data_address, value);
  return true;
}

uint8_t NvVbiosVga::crtc(uint8_t index, int head) {
  uint8_t value = 0;
  (void)read_indexed(kVgaCrtcPort, index, head, &value);   // 0x3d4 is mapped on every generation
  return value;
}

void NvVbiosVga::set_crtc(uint8_t index, uint8_t value, int head) { (void)write_indexed(kVgaCrtcPort, index, head, value); }

uint8_t NvVbiosVga::sequencer(uint8_t index, int head) {
  uint8_t value = 0;
  (void)read_indexed(kVgaSequencerPort, index, head, &value);
  return value;
}

void NvVbiosVga::set_sequencer(uint8_t index, uint8_t value, int head) {
  (void)write_indexed(kVgaSequencerPort, index, head, value);
}

uint16_t NvVbiosVga::remap_mono(uint16_t port, int head) {
  if (port < 0x3d0 || port > 0x3df) return port;
  uint8_t misc = 0;
  if (!read_port(kVgaMiscRead, head, &misc)) [[unlikely]] return port;
  return (misc & 0x01) != 0 ? port : static_cast<uint16_t>(port - 0x20);
}

void NvVbiosVga::set_extended_lock(bool locked) {
  const uint8_t value = locked ? kCrLockValue : kCrUnlockValue;
  if (!chip_is_pre_nv50(chipset_)) {
    set_crtc(kCrLockNv50, value, 0);
    return;
  }
  set_crtc(kCrLockPreNv50, value, 0);
  if (chipset_ == kNv11 && (bar0_.read32(kNv11HeadTie) & (1u << 28)) == 0) set_crtc(kCrLockPreNv50, value, 1);
}

uint8_t NvVbiosVga::owner() {
  if (chipset_ != kNv11) return crtc(kCrOwner, 0);
  if ((bar0_.read32(kNv11HeadTie) & (1u << 28)) != 0) return kVgaOwnerTied;
  const bool sl_a = (crtc(kCrNv11Sl, 0) & 0x80) != 0, tv_a = (crtc(kCrNv11Tv, 0) & 0x01) != 0;
  const bool sl_b = (crtc(kCrNv11Sl, 1) & 0x80) != 0, tv_b = (crtc(kCrNv11Tv, 1) & 0x01) != 0;
  if (sl_a && !tv_a) return kVgaOwnerHeadA;
  if (sl_b && !tv_b) return kVgaOwnerHeadB;
  if (sl_a) return kVgaOwnerHeadA;
  if (sl_b) return kVgaOwnerHeadB;
  return kVgaOwnerHeadA;
}

void NvVbiosVga::set_owner(uint8_t owner) {
  if (chipset_ == kNv11) {
    (void)crtc(kCrLockPreNv50, 0);
    (void)crtc(kCrLockPreNv50, 1);
  }
  set_crtc(kCrOwner, owner, 0);
  if (chipset_ == kNv11) {
    set_crtc(kCrNv11Tie, owner, 0);
    set_crtc(kCrNv11Tie, owner, 0);
  }
}

uint8_t NvVbiosVga::crtc_scratch(uint8_t index, int head) {
  set_crtc(kCrScratchIndex, index, head);
  return crtc(kCrScratchData, head);
}

}  // namespace nv_vbios
}  // namespace hardware
