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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

using I = NvEvoI2cImpl;

constexpr bool nvio_nv50(I impl) { return impl == I::Nv50 || impl == I::G94; }
constexpr bool nvio_gf119(I impl) { return impl == I::Gf117 || impl == I::Gf119 || impl == I::Gk104 || impl == I::Gk110 || impl == I::Gm200; }
constexpr bool pre_nv50(I impl) { return impl == I::Nv04 || impl == I::Nv4e; }

// An NVIO bit-bang port on this implementation.
NvEvoStatus nvio_port(I impl, uint8_t port, NvEvoI2cPort& out) {
  if (nvio_nv50(impl)) {
    if (port >= i2c::kNv50Ports) [[unlikely]] return NvEvoStatus::BadArgument;
    out.pins = NvEvoI2cPins::Nv50;
    out.drive = out.sense = i2c::nv50_port(port);
    return NvEvoStatus::Ok;
  }
  if (port >= i2c::kGf119Ports) [[unlikely]] return NvEvoStatus::BadArgument;
  out.pins = NvEvoI2cPins::Gf119;
  out.drive = out.sense = i2c::gf119_port(port);
  return NvEvoStatus::Ok;
}

}  // namespace

NvEvoStatus nv_evo_i2c_port(const NvEvoChip& chip, bool gsp_rm, const NvEvoCcbEntry& entry, NvEvoI2cPort& out) {
  out = {};
  const I impl = chip.i2c;
  if (impl == I::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gsp_rm && impl == I::Gm200) [[unlikely]] return NvEvoStatus::GspOwned;
  const uint32_t channels = nv_evo_aux_channels(chip);
  switch (entry.type) {
    case NvEvoCcbType::Unused: return NvEvoStatus::NotFound;
    case NvEvoCcbType::Nv04BitBang:
      if (!pre_nv50(impl)) [[unlikely]] return NvEvoStatus::Unsupported;
      out.pins = NvEvoI2cPins::Nv04Crtc;
      out.drive = entry.drive;
      out.sense = entry.sense;
      return NvEvoStatus::Ok;
    case NvEvoCcbType::Nv4eBitBang:
      if (impl != I::Nv4e) [[unlikely]] return NvEvoStatus::Unsupported;
      out.pins = NvEvoI2cPins::Nv4e;
      out.drive = out.sense = i2c::nv4e_line(entry.drive);
      return NvEvoStatus::Ok;
    case NvEvoCcbType::NvioBitBang: {
      if (pre_nv50(impl)) [[unlikely]] return NvEvoStatus::Unsupported;
      if (const NvEvoStatus s = nvio_port(impl, entry.i2c_port, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
      // A shared pad exists only where there are AUX channels (GF117 has none, 12.10.1).
      if (entry.shared && channels != 0) {
        if (entry.aux_port >= channels) [[unlikely]] return NvEvoStatus::BadArgument;
        out.aux = entry.aux_port;
        out.shared = true;
      }
      return NvEvoStatus::Ok;
    }
    case NvEvoCcbType::NvioAux:
      if (channels == 0) [[unlikely]] return NvEvoStatus::Unsupported;
      if (entry.aux_port >= channels) [[unlikely]] return NvEvoStatus::BadArgument;
      out.aux = entry.aux_port;
      out.shared = entry.shared;
      return NvEvoStatus::Ok;
    case NvEvoCcbType::Pmgr: {
      if (!nvio_gf119(impl)) [[unlikely]] return NvEvoStatus::Unsupported;
      const bool has_i2c = entry.i2c_port != NvEvoCcbEntry::kNone, has_aux_port = entry.aux_port != NvEvoCcbEntry::kNone;
      if (!has_i2c && !has_aux_port) return NvEvoStatus::NotFound;   // both 0x1f: an unused entry
      if (has_i2c) {
        if (const NvEvoStatus s = nvio_port(impl, entry.i2c_port, out); s != NvEvoStatus::Ok) [[unlikely]] return s;
      }
      if (has_aux_port && channels != 0) {
        if (entry.aux_port >= channels) [[unlikely]] return NvEvoStatus::BadArgument;
        out.aux = entry.aux_port;
        out.shared = has_i2c;   // the AUX port shares the pad with the I2C port
      } else if (!has_i2c) [[unlikely]] {
        return NvEvoStatus::Unsupported;   // an AUX-only entry on a chip without AUX (GF117)
      }
      return NvEvoStatus::Ok;
    }
  }
  return NvEvoStatus::BadArgument;
}

NvEvoStatus nv_evo_i2c_lookup(const NvEvoChip& chip, bool gsp_rm, const INvEvoBios& bios, uint32_t index, NvEvoI2cPort& out) {
  NvEvoCcbEntry entry;
  if (!bios.ccb_entry(index, entry)) [[unlikely]] return NvEvoStatus::NotFound;
  return nv_evo_i2c_port(chip, gsp_rm, entry, out);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Lines

NvEvoI2cLines::NvEvoI2cLines(driver::IRegisterSpace& bar0, const NvEvoI2cPort& port) : bar0_(bar0), port_(port) {}

uint8_t NvEvoI2cLines::crtc_read(uint32_t index) {
  bar0_.write8(i2c::kCrtcIndex, static_cast<uint8_t>(index));
  return bar0_.read8(i2c::kCrtcData);
}

void NvEvoI2cLines::crtc_write(uint32_t index, uint8_t value) {
  bar0_.write8(i2c::kCrtcIndex, static_cast<uint8_t>(index));
  bar0_.write8(i2c::kCrtcData, value);
}

void NvEvoI2cLines::write_shadow() { bar0_.write32(port_.drive, shadow_); }

void NvEvoI2cLines::init() {
  if (port_.pins == NvEvoI2cPins::Nv50 || port_.pins == NvEvoI2cPins::Gf119) {
    shadow_ = i2c::kBitBangInit;
    write_shadow();
  }
}

void NvEvoI2cLines::set_scl(bool high) {
  switch (port_.pins) {
    case NvEvoI2cPins::Nv04Crtc: {
      const uint8_t v = crtc_read(port_.drive);
      crtc_write(port_.drive, static_cast<uint8_t>((v & ~0x20u) | (high ? 0x20u : 0u) | 0x01u));
      return;
    }
    case NvEvoI2cPins::Nv4e: bar0_.update32(port_.drive, 0x2fu, high ? 0x21u : 0x01u); return;
    case NvEvoI2cPins::Nv50:
    case NvEvoI2cPins::Gf119:
      shadow_ = (shadow_ & ~1u) | (high ? 1u : 0u);
      write_shadow();
      return;
    case NvEvoI2cPins::None: return;
  }
}

void NvEvoI2cLines::set_sda(bool high) {
  switch (port_.pins) {
    case NvEvoI2cPins::Nv04Crtc: {
      const uint8_t v = crtc_read(port_.drive);
      crtc_write(port_.drive, static_cast<uint8_t>((v & ~0x10u) | (high ? 0x10u : 0u) | 0x01u));
      return;
    }
    case NvEvoI2cPins::Nv4e: bar0_.update32(port_.drive, 0x1fu, high ? 0x11u : 0x01u); return;
    case NvEvoI2cPins::Nv50:
    case NvEvoI2cPins::Gf119:
      shadow_ = (shadow_ & ~2u) | (high ? 2u : 0u);
      write_shadow();
      return;
    case NvEvoI2cPins::None: return;
  }
}

bool NvEvoI2cLines::scl() {
  switch (port_.pins) {
    case NvEvoI2cPins::Nv04Crtc: return (crtc_read(port_.sense) >> 2) & 1u;
    case NvEvoI2cPins::Nv4e: return (bar0_.read32(port_.sense) >> 18) & 1u;
    case NvEvoI2cPins::Nv50: return bar0_.read32(port_.sense) & 1u;
    case NvEvoI2cPins::Gf119: return (bar0_.read32(port_.sense) >> 4) & 1u;
    case NvEvoI2cPins::None: return false;
  }
  return false;
}

bool NvEvoI2cLines::sda() {
  switch (port_.pins) {
    case NvEvoI2cPins::Nv04Crtc: return (crtc_read(port_.sense) >> 3) & 1u;
    case NvEvoI2cPins::Nv4e: return (bar0_.read32(port_.sense) >> 19) & 1u;
    case NvEvoI2cPins::Nv50: return (bar0_.read32(port_.sense) >> 1) & 1u;
    case NvEvoI2cPins::Gf119: return (bar0_.read32(port_.sense) >> 5) & 1u;
    case NvEvoI2cPins::None: return false;
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Protocol

NvEvoI2cBus::NvEvoI2cBus(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, const NvEvoI2cPort& port)
    : bar0_(bar0), time_(time), chip_(chip), port_(port), lines_(bar0, port) {}

NvEvoStatus NvEvoI2cBus::init() {
  if (port_.pins == NvEvoI2cPins::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (port_.shared) {
    if (const NvEvoStatus s = nv_evo_pad_mode(bar0_, chip_, port_.aux, NvEvoPadMode::I2c); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  lines_.init();
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoI2cBus::raise_scl() {
  lines_.set_scl(true);
  time_.delay_us(kRiseFallUs);
  // A slave may hold SCL low (clock stretching): wait for the line to follow, 1 us apart, up to 2.2 ms.
  if (!driver::IRegisterSpace::poll(time_, kStretchUs, 1, [&] { return lines_.scl(); })) [[unlikely]] return NvEvoStatus::Timeout;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoI2cBus::start() {
  // Also a repeated start: SDA is released while SCL is low, then SCL goes high, then SDA falls while SCL is high.
  lines_.set_sda(true);
  time_.delay_us(kRiseFallUs);
  if (const NvEvoStatus s = raise_scl(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!lines_.sda()) [[unlikely]] return NvEvoStatus::BusError;
  time_.delay_us(kHoldUs);
  lines_.set_sda(false);
  time_.delay_us(kHoldUs);
  lines_.set_scl(false);
  time_.delay_us(kHoldUs);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoI2cBus::stop() {
  lines_.set_scl(false);
  time_.delay_us(kRiseFallUs);
  lines_.set_sda(false);
  time_.delay_us(kRiseFallUs);
  const NvEvoStatus s = raise_scl();
  time_.delay_us(kHoldUs);
  lines_.set_sda(true);
  time_.delay_us(kHoldUs);
  return s;
}

NvEvoStatus NvEvoI2cBus::write_bit(bool bit) {
  lines_.set_sda(bit);
  time_.delay_us(kRiseFallUs);
  if (const NvEvoStatus s = raise_scl(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  time_.delay_us(kHoldUs);
  lines_.set_scl(false);
  time_.delay_us(kRiseFallUs);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoI2cBus::read_bit(bool& bit) {
  lines_.set_sda(true);
  time_.delay_us(kRiseFallUs);
  if (const NvEvoStatus s = raise_scl(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  time_.delay_us(kHoldUs);
  bit = lines_.sda();
  lines_.set_scl(false);
  time_.delay_us(kRiseFallUs);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoI2cBus::write_byte(uint8_t byte, bool& acked) {
  for (int bit = 7; bit >= 0; --bit) {
    if (const NvEvoStatus s = write_bit((byte >> bit) & 1u); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  bool nack = true;
  if (const NvEvoStatus s = read_bit(nack); s != NvEvoStatus::Ok) [[unlikely]] return s;
  acked = !nack;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoI2cBus::read_byte(uint8_t& byte, bool ack) {
  uint32_t value = 0;
  for (int bit = 0; bit < 8; ++bit) {
    bool b = false;
    if (const NvEvoStatus s = read_bit(b); s != NvEvoStatus::Ok) [[unlikely]] return s;
    value = value << 1 | (b ? 1u : 0u);
  }
  byte = static_cast<uint8_t>(value);
  return write_bit(!ack);   // ACK = SDA low, NACK after the last byte
}

NvEvoStatus NvEvoI2cBus::message(const II2cBus::Message& m) {
  if (const NvEvoStatus s = start(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  bool acked = false;
  if (const NvEvoStatus s = write_byte(static_cast<uint8_t>(m.address << 1 | (m.read ? 1u : 0u)), acked); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!acked) [[unlikely]] return NvEvoStatus::NoDevice;
  for (uint64_t i = 0; i < m.data.size(); ++i) {
    if (m.read) {
      if (const NvEvoStatus s = read_byte(m.data[i], i + 1 < m.data.size()); s != NvEvoStatus::Ok) [[unlikely]] return s;
    } else {
      if (const NvEvoStatus s = write_byte(m.data[i], acked); s != NvEvoStatus::Ok) [[unlikely]] return s;
      if (!acked) [[unlikely]] return NvEvoStatus::Nack;
    }
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoI2cBus::xfer(ArrayView<const II2cBus::Message> messages) {
  if (port_.pins == NvEvoI2cPins::None) [[unlikely]] return NvEvoStatus::Unsupported;
  for (const II2cBus::Message& m : messages) {
    if (m.address > 0x7fu) [[unlikely]] return NvEvoStatus::BadArgument;
  }
  if (messages.empty()) return NvEvoStatus::Ok;
  if (port_.shared) {
    if (const NvEvoStatus s = nv_evo_pad_mode(bar0_, chip_, port_.aux, NvEvoPadMode::I2c); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  NvEvoStatus result = NvEvoStatus::Ok;
  for (const II2cBus::Message& m : messages) {
    result = message(m);
    if (result != NvEvoStatus::Ok) [[unlikely]] break;
  }
  const NvEvoStatus stopped = stop();
  return result != NvEvoStatus::Ok ? result : stopped;
}

bool NvEvoI2cBus::transfer(ArrayView<II2cBus::Message> messages) { return xfer(messages) == NvEvoStatus::Ok; }

NvEvoStatus NvEvoI2cBus::reset_bus() {
  if (port_.pins == NvEvoI2cPins::None) [[unlikely]] return NvEvoStatus::Unsupported;
  lines_.set_sda(true);
  time_.delay_us(kRiseFallUs);
  for (uint32_t i = 0; i < kResetPulses; ++i) {
    lines_.set_scl(false);
    time_.delay_us(kHoldUs);
    lines_.set_scl(true);
    time_.delay_us(kHoldUs);
  }
  if (const NvEvoStatus s = stop(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!lines_.sda()) [[unlikely]] return NvEvoStatus::BusError;
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
