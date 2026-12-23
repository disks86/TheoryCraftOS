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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosI2c.hpp"

namespace hardware {
namespace nv_vbios {

NvVbiosI2cStatus NvVbiosI2cBitBang::attach(const NvVbiosCcbEntry& entry) {
  kind_ = Kind::None;
  switch (entry.type) {
    case NvVbiosCcbType::Nv04BitBang:
      kind_ = Kind::Nv04;
      drive_ = entry.drive;
      sense_ = entry.sense;
      break;
    case NvVbiosCcbType::Nv4eBitBang:
      // The register is read and written 32 bits wide: an offset that is not a multiple of 4 cannot be a register.
      if ((entry.nv4e_offset & 3) != 0) [[unlikely]] return NvVbiosI2cStatus::Unsupported;
      kind_ = Kind::Nv4e;
      reg_ = entry.nv4e_register();
      break;
    case NvVbiosCcbType::NvioBitBang:
      if (generation_ == NvVbiosGpioGeneration::None || generation_ == NvVbiosGpioGeneration::Nv10) [[unlikely]] {
        return NvVbiosI2cStatus::Unsupported;
      }
      if (generation_ >= NvVbiosGpioGeneration::Gf119) {
        reg_ = kI2cGf119Port + kI2cGf119PortStride * entry.port;
        kind_ = Kind::Gf119;
      } else {
        if (entry.port >= sizeof(kI2cNv50Ports) / sizeof(kI2cNv50Ports[0])) [[unlikely]] return NvVbiosI2cStatus::Unsupported;
        reg_ = kI2cNv50Ports[entry.port];
        kind_ = Kind::Nv50;
      }
      // Both pins released (and bit 2 set) when the bus is set up.
      shadow_ = 0x7;
      bar0_.write32(reg_, shadow_);
      return NvVbiosI2cStatus::Ok;
    default:
      return NvVbiosI2cStatus::Unsupported;
  }
  drive_sda(true);
  drive_scl(true);
  return NvVbiosI2cStatus::Ok;
}

uint8_t NvVbiosI2cBitBang::crtc_read(uint8_t index) {
  bar0_.write8(kCrtcIndexHead0, index);
  return bar0_.read8(kCrtcDataHead0);
}

void NvVbiosI2cBitBang::crtc_write(uint8_t index, uint8_t value) {
  bar0_.write8(kCrtcIndexHead0, index);
  bar0_.write8(kCrtcDataHead0, value);
}

void NvVbiosI2cBitBang::drive_scl(bool high) {
  switch (kind_) {
    case Kind::Nv04: {
      const uint8_t value = crtc_read(drive_);
      crtc_write(drive_, static_cast<uint8_t>((high ? value | 0x20 : value & ~0x20) | 0x01));
      break;
    }
    case Kind::Nv4e: bar0_.update32(reg_, 0x2f, high ? 0x21 : 0x01); break;
    case Kind::Nv50:
      shadow_ = high ? shadow_ | 0x1 : shadow_ & ~0x1u;
      bar0_.write32(reg_, shadow_);
      break;
    case Kind::Gf119: bar0_.update32(reg_, 0x1, high ? 0x1 : 0x0); break;
    case Kind::None: break;
  }
}

void NvVbiosI2cBitBang::drive_sda(bool high) {
  switch (kind_) {
    case Kind::Nv04: {
      const uint8_t value = crtc_read(drive_);
      crtc_write(drive_, static_cast<uint8_t>((high ? value | 0x10 : value & ~0x10) | 0x01));
      break;
    }
    case Kind::Nv4e: bar0_.update32(reg_, 0x1f, high ? 0x11 : 0x01); break;
    case Kind::Nv50:
      shadow_ = high ? shadow_ | 0x2 : shadow_ & ~0x2u;
      bar0_.write32(reg_, shadow_);
      break;
    case Kind::Gf119: bar0_.update32(reg_, 0x2, high ? 0x2 : 0x0); break;
    case Kind::None: break;
  }
}

bool NvVbiosI2cBitBang::sense_scl() {
  switch (kind_) {
    case Kind::Nv04: return (crtc_read(sense_) & 0x04) != 0;
    case Kind::Nv4e: return (bar0_.read32(reg_) & (1u << 18)) != 0;
    case Kind::Nv50: return (bar0_.read32(reg_) & 0x1) != 0;
    case Kind::Gf119: return (bar0_.read32(reg_) & 0x10) != 0;
    case Kind::None: return false;
  }
  return false;
}

bool NvVbiosI2cBitBang::sense_sda() {
  switch (kind_) {
    case Kind::Nv04: return (crtc_read(sense_) & 0x08) != 0;
    case Kind::Nv4e: return (bar0_.read32(reg_) & (1u << 19)) != 0;
    case Kind::Nv50: return (bar0_.read32(reg_) & 0x2) != 0;
    case Kind::Gf119: return (bar0_.read32(reg_) & 0x20) != 0;
    case Kind::None: return false;
  }
  return false;
}

// Releases SCL and waits for it to go high: a device may hold it low (clock stretching) for up to 2.2 ms.
bool NvVbiosI2cBitBang::raise_scl() {
  drive_scl(true);
  const uint64_t start = time_.now_us();
  for (;;) {
    time_.delay_us(kI2cRiseFallUs);
    if (sense_scl()) return true;
    if (time_.now_us() - start >= kI2cStretchTimeoutUs) return false;
  }
}

// A start (or repeated start) condition: SDA falls while SCL is high. Entered with SCL in any state.
NvVbiosI2cStatus NvVbiosI2cBitBang::start() {
  drive_sda(true);
  time_.delay_us(kI2cRiseFallUs);
  if (!raise_scl()) [[unlikely]] return NvVbiosI2cStatus::Timeout;
  if (!sense_sda()) [[unlikely]] return NvVbiosI2cStatus::Busy;   // a device holds SDA low: the bus is not idle
  time_.delay_us(kI2cHoldUs);
  drive_sda(false);
  time_.delay_us(kI2cHoldUs);
  drive_scl(false);
  time_.delay_us(kI2cHoldUs);
  return NvVbiosI2cStatus::Ok;
}

// A stop condition: SDA rises while SCL is high; both pins are released afterwards.
void NvVbiosI2cBitBang::stop() {
  drive_scl(false);
  drive_sda(false);
  time_.delay_us(kI2cRiseFallUs);
  // A device that still stretches the clock leaves the bus as it is; the next start reports it.
  if (raise_scl()) time_.delay_us(kI2cHoldUs);
  drive_sda(true);
  time_.delay_us(kI2cHoldUs);
}

NvVbiosI2cStatus NvVbiosI2cBitBang::write_bit(bool bit) {
  drive_sda(bit);
  time_.delay_us(kI2cRiseFallUs);
  if (!raise_scl()) [[unlikely]] return NvVbiosI2cStatus::Timeout;
  time_.delay_us(kI2cHoldUs);
  drive_scl(false);
  time_.delay_us(kI2cHoldUs);
  return NvVbiosI2cStatus::Ok;
}

NvVbiosI2cStatus NvVbiosI2cBitBang::read_bit(bool* bit) {
  drive_sda(true);
  time_.delay_us(kI2cRiseFallUs);
  if (!raise_scl()) [[unlikely]] return NvVbiosI2cStatus::Timeout;
  time_.delay_us(kI2cHoldUs);
  *bit = sense_sda();
  drive_scl(false);
  time_.delay_us(kI2cHoldUs);
  return NvVbiosI2cStatus::Ok;
}

NvVbiosI2cStatus NvVbiosI2cBitBang::write_byte(uint8_t byte) {
  for (int i = 7; i >= 0; --i) {
    const NvVbiosI2cStatus s = write_bit(((byte >> i) & 1) != 0);
    if (s != NvVbiosI2cStatus::Ok) [[unlikely]] return s;
  }
  bool nack = true;
  const NvVbiosI2cStatus s = read_bit(&nack);
  if (s != NvVbiosI2cStatus::Ok) [[unlikely]] return s;
  return nack ? NvVbiosI2cStatus::Nack : NvVbiosI2cStatus::Ok;
}

NvVbiosI2cStatus NvVbiosI2cBitBang::read_byte(bool ack, uint8_t* byte) {
  uint8_t value = 0;
  for (int i = 0; i < 8; ++i) {
    bool bit = false;
    const NvVbiosI2cStatus s = read_bit(&bit);
    if (s != NvVbiosI2cStatus::Ok) [[unlikely]] return s;
    value = static_cast<uint8_t>(value << 1 | (bit ? 1 : 0));
  }
  *byte = value;
  return write_bit(!ack);
}

NvVbiosI2cStatus NvVbiosI2cBitBang::transfer(uint8_t address, ConstByteView data, ByteView out) {
  if (kind_ == Kind::None) [[unlikely]] return NvVbiosI2cStatus::Unsupported;
  NvVbiosI2cStatus s = NvVbiosI2cStatus::Ok;
  const uint8_t a = static_cast<uint8_t>((address & 0x7f) << 1);
  if (!data.empty() || out.empty()) {
    s = start();
    if (s == NvVbiosI2cStatus::Ok) s = write_byte(a);
    for (uint8_t byte : data) {
      if (s != NvVbiosI2cStatus::Ok) break;
      s = write_byte(byte);
    }
  }
  if (s == NvVbiosI2cStatus::Ok && !out.empty()) {
    s = start();
    if (s == NvVbiosI2cStatus::Ok) s = write_byte(static_cast<uint8_t>(a | 1));
    for (uint64_t i = 0; i < out.size() && s == NvVbiosI2cStatus::Ok; ++i) s = read_byte(i + 1 < out.size(), &out[i]);
  }
  stop();
  return s;
}

NvVbiosI2cStatus NvVbiosI2cBitBang::write(uint8_t address, ConstByteView data) { return transfer(address, data, ByteView()); }
NvVbiosI2cStatus NvVbiosI2cBitBang::read(uint8_t address, ByteView out) { return transfer(address, ConstByteView(), out); }
NvVbiosI2cStatus NvVbiosI2cBitBang::write_read(uint8_t address, ConstByteView data, ByteView out) { return transfer(address, data, out); }

}  // namespace nv_vbios
}  // namespace hardware
