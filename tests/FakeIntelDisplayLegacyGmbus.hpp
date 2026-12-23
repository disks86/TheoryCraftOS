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

// A DDC bus behind the legacy display's GMBUS engine and its GPIO pin pairs (DisplayLegacy.md section 12.15), for host tests:
//
// - FakeDdcDevices: the devices on the bus at the byte level: a monitor's EDID EEPROM at 0x50 (one 256-byte segment per two blocks,
//   an offset pointer that a write sets and a read advances) and the E-DDC segment pointer at 0x30 (write-only, reset by a stop).
//   Addresses with no device do not acknowledge.
// - FakeGmbus: GMBUS0..GMBUS5 as a register model. A GMBUS1 command with SW_RDY starts (or repeats) a start condition, sends the index
//   (one byte from GMBUS1 15:8, two from GMBUS5 with 2BYTE_INDEX_EN), then the bytes moved through GMBUS3; GMBUS2 shows HW_RDY while
//   data may move, HW_WAIT_PHASE once the byte count is done, SATOER for a NAK and ACTIVE until the stop. `hang` makes the engine
//   never become ready (the fallback case).
// - FakeDdcLines: the GPIO register of the pin pair as two open-drain lines (wired AND of the host and the device) and a pin-level
//   I2C slave in front of FakeDdcDevices (or any ILineDevice): start and stop detection, bits sampled on the rising clock edge, the
//   device changing the
//   data line after the falling edge, acknowledges. `stretch` makes the device hold the clock low.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <map>
#include <vector>
#include "Allocators/IAllocator.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyGmbus.hpp"

namespace intel_display_legacy_test {

namespace dl = hardware::intel_display_legacy;

// The heap of the host tests (the EDID reader's ByteBuffer).
struct HostAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { free(p); }
};

// The byte-level side of a device behind the pin-level slave (FakeDdcLines).
class ILineDevice {
 public:
  virtual void start() = 0;
  virtual void stop() = 0;
  // The address byte (7-bit address << 1 | read); true if a device acknowledges it.
  virtual bool address(uint8_t byte) = 0;
  // A byte the host writes; true if acknowledged.
  virtual bool write(uint8_t byte) = 0;
  virtual uint8_t read() = 0;
  // An IVCH-style read: the host sends a register byte after the address with the read bit.
  [[nodiscard]] virtual bool register_after_read() const { return false; }

 protected:
  ~ILineDevice() = default;
};

class FakeDdcDevices final : public ILineDevice {
 public:
  static constexpr uint8_t kEdid = 0x50, kSegment = 0x30;

  std::vector<uint8_t> edid;    // all blocks, 128 bytes each
  bool present = true;          // the monitor answers at all
  bool has_segment = true;      // E-DDC segment pointer
  uint32_t nak_address_times = 0;   // the next N address bytes are not acknowledged (a busy device)
  uint32_t starts = 0, stops = 0;
  std::vector<uint8_t> segments_written;
  // An IVCH DVO chip (DisplayLegacy.md 12.13.3) at `ivch_address`: 16-bit registers, written [reg, low, high]; read with the address
  // and the read bit, then the register byte from the host, then the value's bytes (low first) from the chip.
  bool ivch_present = false;
  uint8_t ivch_address = 0x02;
  std::map<uint8_t, uint16_t> ivch;

  [[nodiscard]] bool register_after_read() const override { return ivch_present && address_ == ivch_address; }

  void start() override {
    ++starts;
    address_ = -1;
  }
  void stop() override {
    ++stops;
    segment_ = 0;
    address_ = -1;
  }
  // The address byte (7-bit address << 1 | read); true if a device acknowledges it.
  bool address(uint8_t byte) override {
    const uint8_t a = byte >> 1;
    reading_ = byte & 1u;
    if (ivch_present && a == ivch_address) {
      address_ = a;
      ivch_count_ = 0;
      return true;
    }
    const bool known = present && (a == kEdid || (a == kSegment && has_segment && !reading_));
    if (!known) return false;
    if (nak_address_times > 0) {
      --nak_address_times;
      return false;
    }
    address_ = a;
    return true;
  }
  // A byte the host writes; true if acknowledged.
  bool write(uint8_t byte) override {
    if (ivch_present && address_ == ivch_address) {
      if (reading_ || ivch_count_ == 0) {
        ivch_reg_ = byte;
        ivch_byte_ = 0;
      } else if (ivch_count_ == 1) {
        ivch[ivch_reg_] = static_cast<uint16_t>((ivch[ivch_reg_] & 0xFF00u) | byte);
      } else if (ivch_count_ == 2) {
        ivch[ivch_reg_] = static_cast<uint16_t>((ivch[ivch_reg_] & 0x00FFu) | (uint16_t{byte} << 8));
      } else {
        return false;
      }
      ++ivch_count_;
      return true;
    }
    if (address_ == kSegment) {
      segment_ = byte;
      segments_written.push_back(byte);
      return true;
    }
    if (address_ == kEdid) {
      offset_ = byte;
      return true;
    }
    return false;
  }
  uint8_t read() override {
    if (ivch_present && address_ == ivch_address) {
      const uint16_t value = ivch.count(ivch_reg_) ? ivch[ivch_reg_] : 0;
      return static_cast<uint8_t>(ivch_byte_++ == 0 ? value : value >> 8);
    }
    const uint32_t at = static_cast<uint32_t>(segment_) * 256u + offset_;
    offset_ = static_cast<uint8_t>(offset_ + 1);
    return at < edid.size() ? edid[at] : 0xFF;
  }

 private:
  int address_ = -1;
  bool reading_ = false;
  uint8_t segment_ = 0;
  uint8_t ivch_reg_ = 0;
  uint32_t ivch_byte_ = 0;
  uint32_t ivch_count_ = 0;
  uint8_t offset_ = 0;
};

// A valid EDID: block 0 (header, `extensions`, checksum) and `extensions` CTA blocks, each byte pattern distinct.
inline std::vector<uint8_t> make_edid(uint8_t extensions) {
  std::vector<uint8_t> e((1u + extensions) * 128u);
  for (uint32_t b = 0; b <= extensions; ++b) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) {
      uint8_t v = static_cast<uint8_t>(b * 37u + i * 3u);
      if (b == 0 && i < 8) v = (i == 0 || i == 7) ? 0x00 : 0xFF;
      if (b == 0 && i == 126) v = extensions;
      if (b > 0 && i == 0) v = 0x02;
      e[b * 128u + i] = v;
      sum = static_cast<uint8_t>(sum + v);
    }
    e[b * 128u + 127] = static_cast<uint8_t>(0 - sum);
  }
  return e;
}

class FakeGmbus {
 public:
  FakeGmbus(Rig& rig, FakeDdcDevices& devices) : rig_(rig), devices_(devices) {
    const auto& map = rig.io.map();
    g0_ = map.address(dl::reg::kGmbus0);
    g1_ = map.address(dl::reg::kGmbus1);
    g2_ = map.address(dl::reg::kGmbus2);
    g3_ = map.address(dl::reg::kGmbus3);
    g5_ = map.address(dl::reg::kGmbus5);
    rig.mmio.define(g1_).on_write([this](uint64_t v) { command(static_cast<uint32_t>(v)); });
    rig.mmio.define(g2_).on_read([this](uint64_t) -> uint64_t { return hang ? 0u : status_; });
    rig.mmio.define(g3_)
        .on_write([this](uint64_t v) { data_written(static_cast<uint32_t>(v)); })
        .on_read([this](uint64_t) -> uint64_t { return data_read(); });
    rig.mmio.define(g0_).on_write([this](uint64_t v) {
      pins.push_back(static_cast<uint32_t>(v));
      if (v == 0) release();
    });
  }

  bool hang = false;
  bool stuck_active = false;    // ACTIVE never clears after the stop
  std::vector<uint32_t> pins;   // GMBUS0 values
  std::vector<uint32_t> commands;
  uint32_t index_cycles = 0, two_byte_indexes = 0;

 private:
  void release() {
    if (active_) devices_.stop();
    active_ = false;
    status_ = 0;
  }

  void command(uint32_t v) {
    commands.push_back(v);
    if (v & dl::reg::kGmbusSwClrInt) {
      status_ &= ~(dl::reg::kGmbusSatoer | dl::reg::kGmbusHwRdy | dl::reg::kGmbusHwWaitPhase);
      return;
    }
    if (!(v & dl::reg::kGmbusSwRdy) || hang) return;
    if (v & dl::reg::kGmbusCycleStop) {
      if (active_) devices_.stop();
      active_ = false;
      status_ = stuck_active ? dl::reg::kGmbusActive : 0u;
      return;
    }
    if (status_ & dl::reg::kGmbusSatoer) return;   // the error must be cleared first
    active_ = true;
    status_ = dl::reg::kGmbusActive;
    const uint8_t address = static_cast<uint8_t>((v >> 1) & 0x7F);
    const bool read = v & 1u;
    remaining_ = (v >> 16) & 0x1FF;
    reading_ = read;
    devices_.start();
    if (v & dl::reg::kGmbusCycleIndex) {
      ++index_cycles;
      if (!devices_.address(static_cast<uint8_t>(address << 1))) return nak();
      const uint32_t g5 = static_cast<uint32_t>(rig_.mmio.peek(g5_));
      if (g5 & dl::reg::kGmbus2BYTEIndexEn) {
        ++two_byte_indexes;
        if (!devices_.write(static_cast<uint8_t>(g5 >> 8)) || !devices_.write(static_cast<uint8_t>(g5))) return nak();
      } else if (!devices_.write(static_cast<uint8_t>(v >> 8))) {
        return nak();
      }
      devices_.start();   // the repeated start of the index cycle
    }
    if (!devices_.address(static_cast<uint8_t>((address << 1) | (read ? 1u : 0u)))) return nak();
    if (read) {
      status_ |= remaining_ ? dl::reg::kGmbusHwRdy : dl::reg::kGmbusHwWaitPhase;
      return;
    }
    // The first data word was put in GMBUS3 before the command.
    consume_word(static_cast<uint32_t>(rig_.mmio.peek(g3_)));
  }

  void nak() { status_ = dl::reg::kGmbusActive | dl::reg::kGmbusSatoer; }

  void consume_word(uint32_t word) {
    for (uint32_t b = 0; b < 4 && remaining_ > 0; ++b, --remaining_) {
      if (!devices_.write(static_cast<uint8_t>(word >> (8 * b)))) return nak();
    }
    status_ |= dl::reg::kGmbusHwRdy;
    if (remaining_ == 0) status_ |= dl::reg::kGmbusHwWaitPhase;
  }

  void data_written(uint32_t v) {
    if (!active_ || reading_ || remaining_ == 0 || (status_ & dl::reg::kGmbusSatoer)) return;   // the pre-load of a first word
    consume_word(v);
  }

  uint32_t data_read() {
    if (!active_ || !reading_ || !(status_ & dl::reg::kGmbusHwRdy)) return 0;
    uint32_t word = 0;
    for (uint32_t b = 0; b < 4 && remaining_ > 0; ++b, --remaining_) word |= static_cast<uint32_t>(devices_.read()) << (8 * b);
    if (remaining_ == 0) status_ = (status_ & ~dl::reg::kGmbusHwRdy) | dl::reg::kGmbusHwWaitPhase;
    return word;
  }

  Rig& rig_;
  FakeDdcDevices& devices_;
  uint64_t g0_ = 0, g1_ = 0, g2_ = 0, g3_ = 0, g5_ = 0;
  uint32_t status_ = 0;
  uint32_t remaining_ = 0;
  bool reading_ = false;
  bool active_ = false;
};

class FakeDdcLines {
 public:
  FakeDdcLines(Rig& rig, ILineDevice& devices, uint32_t gpio) : rig_(rig), devices_(devices) {
    offset_ = rig.io.map().address(dl::reg::kGpio, gpio);
    rig.mmio.define(offset_)
        .on_write([this](uint64_t v) { written(static_cast<uint32_t>(v)); })
        .on_read([this](uint64_t stored) -> uint64_t {
          uint32_t value = static_cast<uint32_t>(stored) & ~(dl::reg::kGpioClockValIn | dl::reg::kGpioDataValIn);
          if (scl()) value |= dl::reg::kGpioClockValIn;
          if (sda()) value |= dl::reg::kGpioDataValIn;
          return value;
        });
  }

  bool stretch = false;
  uint32_t starts = 0, stops = 0;
  uint32_t preserved_lost = 0;   // writes that dropped the pull-up bits the register held
  bool pullups_disabled = false;

  void set_pullup_bits(uint32_t bits) {
    rig_.mmio.poke(offset_, bits);
    pullups_disabled = bits != 0;
    keep_ = bits;
  }

 private:
  enum class State : uint8_t { Idle, Receive, AckOut, Send, AckIn };

  bool scl() const { return !host_scl_low_ && !stretch; }
  bool sda() const { return !host_sda_low_ && !dev_sda_low_; }

  void written(uint32_t v) {
    if ((v & keep_) != keep_) ++preserved_lost;
    const bool old_scl = scl(), old_sda = sda();
    if (v & dl::reg::kGpioClockDirMask) host_scl_low_ = (v & dl::reg::kGpioClockDirOut) && !(v & dl::reg::kGpioClockValOut);
    if (v & dl::reg::kGpioDataDirMask) host_sda_low_ = (v & dl::reg::kGpioDataDirOut) && !(v & dl::reg::kGpioDataValOut);
    const bool new_scl = scl(), new_sda = sda();
    if (old_scl && new_scl && old_sda != new_sda) {
      if (!new_sda) {   // start (or repeated start)
        ++starts;
        devices_.start();
        state_ = State::Receive;
        bits_ = 0;
        shift_ = 0;
        address_phase_ = true;
        dev_sda_low_ = false;
      } else {          // stop
        ++stops;
        devices_.stop();
        state_ = State::Idle;
        dev_sda_low_ = false;
      }
      return;
    }
    if (!old_scl && new_scl) rising();
    if (old_scl && !new_scl) falling();
  }

  void rising() {
    if (state_ == State::Receive) {
      shift_ = static_cast<uint8_t>((shift_ << 1) | (sda() ? 1u : 0u));
      ++bits_;
    } else if (state_ == State::AckIn) {
      host_acked_ = !sda();
    }
  }

  void falling() {
    switch (state_) {
      case State::Idle: break;
      case State::Receive:
        if (bits_ == 8) {
          bool ack;
          if (address_phase_) {
            ack = devices_.address(shift_);
            reading_ = shift_ & 1u;
            address_phase_ = false;
            register_first_ = reading_ && devices_.register_after_read();
          } else {
            ack = devices_.write(shift_);
            register_first_ = false;
          }
          bits_ = 0;
          shift_ = 0;
          if (ack) {
            dev_sda_low_ = true;
            state_ = State::AckOut;
          } else {
            state_ = State::Idle;   // ignore the rest until a start
          }
        }
        break;
      case State::AckOut:
        dev_sda_low_ = false;
        if (reading_ && !register_first_) {
          load_byte();
        } else {
          state_ = State::Receive;
        }
        break;
      case State::Send:
        if (++bits_ < 8) {
          dev_sda_low_ = !((byte_ >> (7 - bits_)) & 1u);
        } else {
          dev_sda_low_ = false;
          state_ = State::AckIn;
        }
        break;
      case State::AckIn:
        if (host_acked_) {
          load_byte();
        } else {
          state_ = State::Idle;
        }
        break;
    }
  }

  void load_byte() {
    byte_ = devices_.read();
    bits_ = 0;
    dev_sda_low_ = !(byte_ & 0x80u);
    state_ = State::Send;
  }

  Rig& rig_;
  ILineDevice& devices_;
  uint64_t offset_ = 0;
  uint32_t keep_ = 0;
  bool host_scl_low_ = false, host_sda_low_ = false, dev_sda_low_ = false;
  State state_ = State::Idle;
  uint8_t shift_ = 0, byte_ = 0;
  uint32_t bits_ = 0;
  bool address_phase_ = false, reading_ = false, host_acked_ = false;
  bool register_first_ = false;   // an IVCH read: the host sends the register byte before the chip sends
};

}  // namespace intel_display_legacy_test
