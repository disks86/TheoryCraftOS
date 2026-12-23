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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

NvEvoStatus nv_evo_nv04_config(const NvEvoChip& chip, uint16_t pci_device_id, NvEvoNv04Config& out) {
  if (chip.family != NvEvoFamily::Nv04) [[unlikely]] return NvEvoStatus::BadArgument;
  NvEvoNv04Config c;
  c.chipset = chip.chipset;
  c.pci_device_id = pci_device_id;
  c.heads = static_cast<uint8_t>(nv_evo_nv04_heads(chip.chipset, pci_device_id));
  c.nv11 = (pci_device_id & 0x0ff0u) == 0x0110u;
  c.gf4 = c.heads == 2 && !c.nv11;
  // NV30NV40.md "Writing a PLL": 0x30 and 0x35 fold the second stage into the first register; 0x31, 0x36 and Curie use a second one.
  const uint32_t cs = chip.chipset;
  c.pll = cs == 0x30 || cs == 0x35                 ? NvEvoNv04PllForm::Folded
          : cs == 0x31 || cs == 0x36 || cs >= 0x40 ? NvEvoNv04PllForm::TwoRegister
                                                   : NvEvoNv04PllForm::Single;
  out = c;
  return NvEvoStatus::Ok;
}

NvEvoNv04Vga::NvEvoNv04Vga(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoNv04Config& config)
    : bar0_(bar0), time_(time), config_(config) {}

NvEvoStatus NvEvoNv04Vga::check_head(uint32_t head) const {
  if (head >= config_.heads) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

uint8_t NvEvoNv04Vga::crtc(uint32_t head, uint8_t index) {
  bar0_.write8(nv04::kCrtcIndex + cio(head), index);
  return bar0_.read8(nv04::kCrtcData + cio(head));
}

void NvEvoNv04Vga::set_crtc(uint32_t head, uint8_t index, uint8_t value) {
  bar0_.write8(nv04::kCrtcIndex + cio(head), index);
  bar0_.write8(nv04::kCrtcData + cio(head), value);
}

void NvEvoNv04Vga::update_crtc(uint32_t head, uint8_t index, uint8_t mask, uint8_t value) {
  const uint8_t old = crtc(head, index);
  set_crtc(head, index, static_cast<uint8_t>((old & ~mask) | (value & mask)));
}

uint8_t NvEvoNv04Vga::cr58(uint32_t head, uint8_t sub) {
  set_crtc(head, nv04::cr::kSubIndex, static_cast<uint8_t>(sub & 0xfu));
  return crtc(head, nv04::cr::kSubData);
}

void NvEvoNv04Vga::set_cr58(uint32_t head, uint8_t sub, uint8_t value) {
  set_crtc(head, nv04::cr::kSubIndex, static_cast<uint8_t>(sub & 0xfu));
  set_crtc(head, nv04::cr::kSubData, value);
}

uint8_t NvEvoNv04Vga::attr(uint32_t head, uint8_t index, bool display_on) {
  (void)input_status1(head);   // resets the index/data flip-flop
  bar0_.write8(nv04::kAttrIndex + cio(head), static_cast<uint8_t>((index & 0x1fu) | (display_on ? 0x20u : 0u)));
  return bar0_.read8(nv04::kAttrRead + cio(head));
}

void NvEvoNv04Vga::set_attr(uint32_t head, uint8_t index, uint8_t value, bool display_on) {
  (void)input_status1(head);
  bar0_.write8(nv04::kAttrIndex + cio(head), static_cast<uint8_t>((index & 0x1fu) | (display_on ? 0x20u : 0u)));
  bar0_.write8(nv04::kAttrIndex + cio(head), value);
}

void NvEvoNv04Vga::attr_display_on(uint32_t head) {
  (void)input_status1(head);
  bar0_.write8(nv04::kAttrIndex + cio(head), 0x20);
}

uint8_t NvEvoNv04Vga::seq(uint32_t head, uint8_t index) {
  bar0_.write8(nv04::kSeqIndex + config_.vio_offset(head), index);
  return bar0_.read8(nv04::kSeqData + config_.vio_offset(head));
}

void NvEvoNv04Vga::set_seq(uint32_t head, uint8_t index, uint8_t value) {
  bar0_.write8(nv04::kSeqIndex + config_.vio_offset(head), index);
  bar0_.write8(nv04::kSeqData + config_.vio_offset(head), value);
}

uint8_t NvEvoNv04Vga::gr(uint32_t head, uint8_t index) {
  bar0_.write8(nv04::kGrIndex + config_.vio_offset(head), index);
  return bar0_.read8(nv04::kGrData + config_.vio_offset(head));
}

void NvEvoNv04Vga::set_gr(uint32_t head, uint8_t index, uint8_t value) {
  bar0_.write8(nv04::kGrIndex + config_.vio_offset(head), index);
  bar0_.write8(nv04::kGrData + config_.vio_offset(head), value);
}

uint8_t NvEvoNv04Vga::misc(uint32_t head) { return bar0_.read8(nv04::kMiscRead + config_.vio_offset(head)); }
void NvEvoNv04Vga::set_misc(uint32_t head, uint8_t value) { bar0_.write8(nv04::kMiscWrite + config_.vio_offset(head), value); }
uint8_t NvEvoNv04Vga::input_status0(uint32_t head) { return bar0_.read8(nv04::kInputStatus0 + cio(head)); }
uint8_t NvEvoNv04Vga::input_status1(uint32_t head) { return bar0_.read8(nv04::kInputStatus1 + cio(head)); }

NvEvoStatus NvEvoNv04Vga::read_palette(uint32_t head, ArrayView<uint8_t> out) {
  if (out.size() != kPaletteBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  bar0_.write8(nv04::kPaletteReadIndex + cio(head), 0);
  for (uint8_t& byte : out) byte = bar0_.read8(nv04::kPaletteData + cio(head));
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoNv04Vga::write_palette(uint32_t head, ArrayView<const uint8_t> rgb) {
  if (rgb.size() != kPaletteBytes) [[unlikely]] return NvEvoStatus::BadArgument;
  bar0_.write8(nv04::kPaletteWriteIndex + cio(head), 0);
  for (const uint8_t byte : rgb) bar0_.write8(nv04::kPaletteData + cio(head), byte);
  return NvEvoStatus::Ok;
}

uint8_t NvEvoNv04Vga::pixel_mask(uint32_t head) { return bar0_.read8(nv04::kPixelMask + cio(head)); }
void NvEvoNv04Vga::set_pixel_mask(uint32_t head, uint8_t value) { bar0_.write8(nv04::kPixelMask + cio(head), value); }

NvEvoNv04Rgb NvEvoNv04Vga::palette_entry(uint32_t head, uint8_t index) {
  bar0_.write8(nv04::kPaletteReadIndex + cio(head), index);
  NvEvoNv04Rgb rgb;
  rgb.r = bar0_.read8(nv04::kPaletteData + cio(head));
  rgb.g = bar0_.read8(nv04::kPaletteData + cio(head));
  rgb.b = bar0_.read8(nv04::kPaletteData + cio(head));
  return rgb;
}

void NvEvoNv04Vga::set_palette_entry(uint32_t head, uint8_t index, NvEvoNv04Rgb rgb) {
  bar0_.write8(nv04::kPaletteWriteIndex + cio(head), index);
  bar0_.write8(nv04::kPaletteData + cio(head), rgb.r);
  bar0_.write8(nv04::kPaletteData + cio(head), rgb.g);
  bar0_.write8(nv04::kPaletteData + cio(head), rgb.b);
}

void NvEvoNv04Vga::set_locked(uint32_t head, bool locked) {
  set_crtc(head, nv04::cr::kLock, locked ? nv04::cr::kLockValue : nv04::cr::kUnlockValue);
}

uint8_t NvEvoNv04Vga::lock_state(uint32_t head) { return crtc(head, nv04::cr::kLock); }

uint8_t NvEvoNv04Vga::owner() {
  if (config_.nv11 && (bar0_.read32(nv04::kNv11Tied) & nv04::kNv11TiedBit) != 0) return nv04::cr::kOwnerTied;
  return crtc(0, nv04::cr::kOwner);
}

NvEvoStatus NvEvoNv04Vga::select_head(uint32_t head) {
  if (check_head(head) != NvEvoStatus::Ok) [[unlikely]] return NvEvoStatus::BadArgument;
  if (!config_.two_heads()) return NvEvoStatus::Ok;
  const uint8_t value = head != 0 ? nv04::cr::kOwnerHeadB : nv04::cr::kOwnerHeadA;
  if (!config_.nv11) {
    set_crtc(0, nv04::cr::kOwner, value);
    return NvEvoStatus::Ok;
  }
  // NV11 (6.1, 16): the owner change does not take reliably; read CR1F of both heads, write CR44, then the dummy CR2E twice.
  for (uint32_t attempt = 0; attempt < kOwnerTries; ++attempt) {
    (void)crtc(0, nv04::cr::kLock);
    (void)crtc(1, nv04::cr::kLock);
    set_crtc(0, nv04::cr::kOwner, value);
    set_crtc(0, nv04::cr::kOwnerDummy, value);
    set_crtc(0, nv04::cr::kOwnerDummy, value);
    if (owner() == value) return NvEvoStatus::Ok;
  }
  return NvEvoStatus::Timeout;
}

void NvEvoNv04Vga::sequencer_reset(uint32_t head, bool begin) { set_seq(head, 0x00, begin ? 0x01 : 0x03); }

void NvEvoNv04Vga::set_screen_off(uint32_t head, bool off) {
  const uint8_t sr01 = seq(head, 0x01);
  sequencer_reset(head, true);
  set_seq(head, 0x01, static_cast<uint8_t>(off ? sr01 | 0x20u : sr01 & ~0x20u));
  sequencer_reset(head, false);
}

void NvEvoNv04Vga::protect(uint32_t head, bool on, bool screen_on_after) {
  const uint8_t sr01 = seq(head, 0x01);
  if (on) {
    sequencer_reset(head, true);
    set_seq(head, 0x01, static_cast<uint8_t>(sr01 | 0x20u));
    return;
  }
  if (screen_on_after) set_seq(head, 0x01, static_cast<uint8_t>(sr01 & ~0x20u));
  sequencer_reset(head, false);
}

NvEvoStatus NvEvoNv04Vga::wait_vertical_retrace(uint32_t head) {
  static constexpr uint64_t kIntervalUs = 20;
  bool lost = false;
  const auto in_retrace = [&](bool wanted) {
    const uint8_t status = input_status1(head);
    if (status == 0xff) {
      lost = true;
      return true;
    }
    return ((status & nv04::input_status1::kVerticalRetrace) != 0) == wanted;
  };
  if (!driver::IRegisterSpace::poll(time_, kRetraceTimeoutUs, kIntervalUs, [&] { return in_retrace(true); })) [[unlikely]]
    return NvEvoStatus::Timeout;
  if (lost) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (!driver::IRegisterSpace::poll(time_, kRetraceTimeoutUs, kIntervalUs, [&] { return in_retrace(false); })) [[unlikely]]
    return NvEvoStatus::Timeout;
  if (lost) [[unlikely]] return NvEvoStatus::DeviceLost;
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
