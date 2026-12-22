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

// How a driver unit reaches registers, and the one thing every unit is written against so that a host test can put a register model (tests/RegisterModel.hpp)
// where the device would be. It unifies the styles the tree grew before it (MmioRegion used directly, intel_gt::IRegisterBank, nv::INvRegisters, INpuRegisters):
// those stay as they are, and Driver/RegisterAdapters.hpp wraps either way round, so a unit that reuses existing vendor code hands it the same model.
//
//   driver::MmioRegisterSpace pc(pc_window);            // the kernel: a mapped window
//   pc.write32(kPcBaseAddress, list_address);
//   if (!pc.poll32(kStatus, kBusy, 0, time, 10'000, 100)) [[unlikely]] return Error::Timeout;
//
// Offsets are bytes from the start of the space. Accesses have the exact width asked for and must be naturally aligned. A space is not synchronized: a
// read-modify-write (update32) or an index/data pair is serialized by its owner.
#pragma once
#include <stdint.h>
#include "Hardware/Mmio.hpp"
#include "Utility/Bounds.hpp"

namespace hardware::driver {

// Time as a driver sees it: how long it has been, and waiting. The kernel's is KernelTimeSource (Driver/KernelTimeSource.hpp); a test's (tests/FakeDriverTime.hpp) moves
// only when the driver waits, so a timeout that takes half a second on hardware takes none in a test and is exact.
class ITimeSource {
 public:
  virtual uint64_t now_us() const = 0;
  // Waits at least `us` microseconds; may put the thread to sleep, so never under a spin lock or in an interrupt handler.
  virtual void delay_us(uint64_t us) = 0;

 protected:
  constexpr ITimeSource() = default;
  ~ITimeSource() = default;
};

class IRegisterSpace {
 public:
  // `bytes` is 1, 2, 4 or 8. A space that cannot do a width (a device with 32-bit registers only) answers all-ones and drops the write.
  virtual uint64_t read(uint64_t offset, uint8_t bytes) = 0;
  virtual void write(uint64_t offset, uint8_t bytes, uint64_t value) = 0;
  // How many bytes of offsets there are.
  virtual uint64_t length() const = 0;

  uint8_t read8(uint64_t offset) { return static_cast<uint8_t>(read(offset, 1)); }
  uint16_t read16(uint64_t offset) { return static_cast<uint16_t>(read(offset, 2)); }
  uint32_t read32(uint64_t offset) { return static_cast<uint32_t>(read(offset, 4)); }
  uint64_t read64(uint64_t offset) { return read(offset, 8); }
  void write8(uint64_t offset, uint8_t value) { write(offset, 1, value); }
  void write16(uint64_t offset, uint16_t value) { write(offset, 2, value); }
  void write32(uint64_t offset, uint32_t value) { write(offset, 4, value); }
  void write64(uint64_t offset, uint64_t value) { write(offset, 8, value); }
  // A 64-bit register the device wants as two 32-bit accesses, low half first.
  uint64_t read64_split(uint64_t offset) {
    const uint64_t low = read32(offset);
    return low | (uint64_t{read32(offset + 4)} << 32);
  }
  void write64_split(uint64_t offset, uint64_t value) {
    write32(offset, static_cast<uint32_t>(value));
    write32(offset + 4, static_cast<uint32_t>(value >> 32));
  }

  // Masked update: the bits of `mask` take those of `value`, the others keep what was read. Returns what was read.
  uint32_t update32(uint64_t offset, uint32_t mask, uint32_t value) {
    const uint32_t old = read32(offset);
    write32(offset, (old & ~mask) | (value & mask));
    return old;
  }
  uint16_t update16(uint64_t offset, uint16_t mask, uint16_t value) {
    const uint16_t old = read16(offset);
    write16(offset, static_cast<uint16_t>((old & ~mask) | (value & mask)));
    return old;
  }
  uint8_t update8(uint64_t offset, uint8_t mask, uint8_t value) {
    const uint8_t old = read8(offset);
    write8(offset, static_cast<uint8_t>((old & ~mask) | (value & mask)));
    return old;
  }
  uint64_t update64(uint64_t offset, uint64_t mask, uint64_t value) {
    const uint64_t old = read64(offset);
    write64(offset, (old & ~mask) | (value & mask));
    return old;
  }
  void set_bits32(uint64_t offset, uint32_t bits) { update32(offset, bits, bits); }
  void clear_bits32(uint64_t offset, uint32_t bits) { update32(offset, bits, 0); }
  // A register whose upper half says which bits of the lower half a write changes (Rockchip CRU/PMU/GRF "write-mask" registers): no read is needed.
  void write_masked16(uint64_t offset, uint16_t mask, uint16_t value) { write32(offset, (uint32_t{mask} << 16) | (value & mask)); }

  // Reads until (value & mask) == expected: at once, then every `interval_us` until `timeout_us` have passed, and once more after that (a thread that was
  // preempted for the whole time still sees a device that became ready meanwhile). False on a timeout; `last`, if given, gets the last value read either way.
  [[nodiscard]] bool poll32(uint64_t offset, uint32_t mask, uint32_t expected, ITimeSource& time, uint64_t timeout_us, uint64_t interval_us, uint32_t* last = nullptr) {
    return poll(time, timeout_us, interval_us, [&] {
      const uint32_t value = read32(offset);
      if (last) *last = value;
      return (value & mask) == expected;
    });
  }
  [[nodiscard]] bool poll64(uint64_t offset, uint64_t mask, uint64_t expected, ITimeSource& time, uint64_t timeout_us, uint64_t interval_us, uint64_t* last = nullptr) {
    return poll(time, timeout_us, interval_us, [&] {
      const uint64_t value = read64(offset);
      if (last) *last = value;
      return (value & mask) == expected;
    });
  }
  // The same loop for any condition (several registers, a field compare): `ready` is called until it returns true.
  template <class Ready>
  [[nodiscard]] static bool poll(ITimeSource& time, uint64_t timeout_us, uint64_t interval_us, Ready&& ready) {
    const uint64_t start = time.now_us();
    for (;;) {
      if (ready()) return true;
      if (time.now_us() - start >= timeout_us) break;   // (a timeout is part of normal operation for a caller that probes: no hint)
      time.delay_us(interval_us ? interval_us : 1);
    }
    return ready();
  }

 protected:
  constexpr IRegisterSpace() = default;
  ~IRegisterSpace() = default;
};

// A mapped window (IRegisterMapper::map_registers). MmioRegion checks every access: one outside the window stops the OS, as for every other driver.
class MmioRegisterSpace final : public IRegisterSpace {
 public:
  constexpr MmioRegisterSpace() = default;
  explicit constexpr MmioRegisterSpace(const MmioRegion& region) : region_(region) {}
  const MmioRegion& region() const { return region_; }
  bool valid() const { return region_.valid(); }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    switch (bytes) {
      case 1: return region_.read8(offset);
      case 2: return region_.read16(offset);
      case 4: return region_.read32(offset);
      case 8: return region_.read64(offset);
      default: bounds_violation("MmioRegisterSpace::read width", bytes, 8);
    }
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    switch (bytes) {
      case 1: region_.write8(offset, static_cast<uint8_t>(value)); return;
      case 2: region_.write16(offset, static_cast<uint16_t>(value)); return;
      case 4: region_.write32(offset, static_cast<uint32_t>(value)); return;
      case 8: region_.write64(offset, value); return;
      default: bounds_violation("MmioRegisterSpace::write width", bytes, 8);
    }
  }
  uint64_t length() const override { return region_.length(); }

 private:
  MmioRegion region_;
};

// A part of another space at a fixed offset (a block of a device whose blocks share one window, a second instance of an IP at another base). An access outside
// the part stops the OS, like one outside a mapped window.
class RegisterWindow final : public IRegisterSpace {
 public:
  RegisterWindow(IRegisterSpace& inner, uint64_t offset, uint64_t length) : inner_(inner), offset_(offset), length_(length) {
    if (offset > inner.length() || length > inner.length() - offset) [[unlikely]] bounds_violation("RegisterWindow", offset + length, inner.length());
  }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    check(offset, bytes);
    return inner_.read(offset_ + offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    check(offset, bytes);
    inner_.write(offset_ + offset, bytes, value);
  }
  uint64_t length() const override { return length_; }

 private:
  void check(uint64_t offset, uint8_t bytes) const {
    if (offset > length_ || bytes > length_ - offset) [[unlikely]] bounds_violation("RegisterWindow", offset, length_);
  }
  IRegisterSpace& inner_;
  uint64_t offset_, length_;
};

// Registers reached through an index register and a data register (PCIE/SMC/UVD/DIDT on AMD, VGA CRTC/sequencer, Intel sideband, PLL banks...): write the index, then read or
// write the data. The pair is not atomic: the owner holds its lock around each call.
class IndexedRegisters {
 public:
  // `index_bytes` and `data_bytes` are the access widths (1, 2 or 4).
  IndexedRegisters(IRegisterSpace& space, uint64_t index_offset, uint64_t data_offset, uint8_t index_bytes = 4, uint8_t data_bytes = 4)
      : space_(space), index_offset_(index_offset), data_offset_(data_offset), index_bytes_(index_bytes), data_bytes_(data_bytes) {}

  uint32_t read(uint32_t index) {
    space_.write(index_offset_, index_bytes_, index);
    return static_cast<uint32_t>(space_.read(data_offset_, data_bytes_));
  }
  void write(uint32_t index, uint32_t value) {
    space_.write(index_offset_, index_bytes_, index);
    space_.write(data_offset_, data_bytes_, value);
  }
  uint32_t update(uint32_t index, uint32_t mask, uint32_t value) {
    const uint32_t old = read(index);
    space_.write(data_offset_, data_bytes_, (old & ~mask) | (value & mask));   // (the index is still selected)
    return old;
  }

 private:
  IRegisterSpace& space_;
  uint64_t index_offset_, data_offset_;
  uint8_t index_bytes_, data_bytes_;
};

// A register and one of its fields, for tables of register values: shifts the value into place and back.
struct RegisterField {
  uint8_t shift = 0;
  uint8_t bits = 0;
  constexpr uint32_t mask() const { return (bits >= 32 ? ~uint32_t{0} : ((uint32_t{1} << bits) - 1)) << shift; }
  constexpr uint32_t place(uint32_t value) const { return (value << shift) & mask(); }
  constexpr uint32_t take(uint32_t reg) const { return (reg & mask()) >> shift; }
};

}  // namespace hardware::driver
