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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"

namespace hardware::amd_radeon {

namespace {

constexpr uint32_t kGpioVgaDdc = 0x60, kGpioDviDdc = 0x64, kGpioMonid = 0x68, kGpioCrt2Ddc = 0x6c;

// 10.1.
constexpr uint32_t kI2cCntl0 = 0x0090, kI2cCntl1 = 0x0094, kI2cData = 0x0098;
constexpr uint32_t kDviI2cCntl0 = 0x02e0, kDviI2cCntl1 = 0x02e4, kDviI2cData = 0x02e8;
constexpr uint32_t kI2cDone = 0x1, kI2cNack = 0x2, kI2cHalt = 0x4, kI2cSoftRst = 0x20, kI2cDriveEn = 0x40, kI2cStart = 0x100,
                   kI2cStop = 0x200, kI2cReceive = 0x400, kI2cAbort = 0x800, kI2cGo = 0x1000, kI2cEn = 0x20000;
constexpr uint32_t kI2cReset = kI2cDone | kI2cNack | kI2cHalt | kI2cSoftRst;
constexpr uint32_t kPinSelShift = 3, kSelDdc1 = 0, kSelDdc3 = 2;

// 10.2.
constexpr uint32_t kDcI2cStatus1 = 0x7d30, kDcI2cReset = 0x7d34, kDcI2cControl1 = 0x7d38, kDcI2cControl2 = 0x7d3c,
                   kDcI2cControl3 = 0x7d40, kDcI2cData = 0x7d44, kDcI2cArbitration = 0x7d50, kDcPadHandover = 0x0494;
constexpr uint32_t kDcDone = 0x1, kDcNack = 0x2, kDcHalt = 0x4, kDcGo = 0x8;
constexpr uint32_t kDcSoftReset = 0x1, kDcAbort = 0x100;
constexpr uint32_t kDcStart = 0x1, kDcStop = 0x2, kDcReceive = 0x4, kDcEn = 0x100;
constexpr uint32_t kDcSwWants = 0x1, kDcSwCan = 0x2, kDcSwDone = 0x100;
constexpr uint32_t kDcDdc1Mask = 0x7e40, kDcDdc2Mask = 0x7e50, kDcDdc3Mask = 0x7e60;

bool r100_class(const AmdRadeonChip& c) {
  return c.is(Family::R100) || c.is(Family::RV100) || c.is(Family::RS100) || c.is(Family::RV200) || c.is(Family::RS200) ||
         c.is(Family::RS300);
}

class ClockLock {
 public:
  explicit ClockLock(IAmdRadeonI2cClock* clock) : clock_(clock) {
    if (clock_ != nullptr) clock_->lock_clocks();
  }
  ~ClockLock() {
    if (clock_ != nullptr) clock_->unlock_clocks();
  }
  ClockLock(const ClockLock&) = delete;
  ClockLock& operator=(const ClockLock&) = delete;

 private:
  IAmdRadeonI2cClock* clock_;
};

void set_busy(AmdRadeonI2cDevice& device, bool busy) {
  if (device.scratch() != nullptr) device.scratch()->set_hw_i2c_busy(busy);
}

}  // namespace

// --- Line records.

RadeonI2cLines i2c_lines_of(const CombiosI2cBus& bus, bool hw_capable) {
  RadeonI2cLines l;
  l.id = bus.id;
  if (bus.kind == CombiosI2cBus::Kind::MmEngine) {
    l.valid = true;
    l.mm_i2c = true;
    l.hw_capable = true;
    return l;
  }
  if (bus.kind != CombiosI2cBus::Kind::Gpio) return l;
  l.valid = true;
  l.hw_capable = hw_capable;
  l.mask_clk_reg = l.mask_data_reg = bus.mask_reg;
  l.a_clk_reg = l.a_data_reg = bus.a_reg;
  l.en_clk_reg = l.en_data_reg = bus.en_reg;
  l.y_clk_reg = l.y_data_reg = bus.y_reg;
  l.mask_clk = bus.mask_clk, l.mask_data = bus.mask_data, l.a_clk = bus.a_clk, l.a_data = bus.a_data;
  l.en_clk = bus.en_clk, l.en_data = bus.en_data, l.y_clk = bus.y_clk, l.y_data = bus.y_data;
  return l;
}

RadeonI2cLines i2c_lines_of(const AtomI2c::Bus& bus) {
  RadeonI2cLines l;
  if (!bus.valid) return l;
  l.valid = true;
  l.hw_capable = bus.hw_capable;
  l.mm_i2c = bus.mm_i2c;
  l.id = bus.id;
  l.mask_clk_reg = bus.mask_clk_reg * 4, l.mask_data_reg = bus.mask_data_reg * 4;
  l.a_clk_reg = bus.a_clk_reg * 4, l.a_data_reg = bus.a_data_reg * 4;
  l.en_clk_reg = bus.en_clk_reg * 4, l.en_data_reg = bus.en_data_reg * 4;
  l.y_clk_reg = bus.y_clk_reg * 4, l.y_data_reg = bus.y_data_reg * 4;
  l.mask_clk = bus.mask_clk_mask, l.mask_data = bus.mask_data_mask, l.a_clk = bus.a_clk_mask, l.a_data = bus.a_data_mask;
  l.en_clk = bus.en_clk_mask, l.en_data = bus.en_data_mask, l.y_clk = bus.y_clk_mask, l.y_data = bus.y_data_mask;
  return l;
}

bool legacy_hw_capable(const AmdRadeonChip& c, uint32_t reg) {
  if (r100_class(c)) return reg == kGpioDviDdc;
  if (c.is(Family::R200)) return reg == kGpioDviDdc || reg == kGpioMonid;
  if (c.is(Family::RV250) || c.is(Family::RV280)) return reg == kGpioVgaDdc || reg == kGpioDviDdc || reg == kGpioCrt2Ddc;
  if (c.is(Family::R300) || c.is(Family::R350) || c.is(Family::RV350) || c.is(Family::RV380) || c.is(Family::RS400) ||
      c.is(Family::RS480)) {
    return reg == kGpioVgaDdc || reg == kGpioDviDdc;
  }
  return false;
}

bool legacy_pin_select(const AmdRadeonChip& c, uint32_t reg, uint32_t* select) {
  int32_t value = -1;
  if (r100_class(c)) {
    value = reg == kGpioDviDdc ? 0 : -1;
  } else if (c.is(Family::R200)) {
    value = reg == kGpioDviDdc ? 0 : reg == kGpioMonid ? 2 : -1;
  } else if (c.is(Family::RV250) || c.is(Family::RV280)) {
    value = reg == kGpioVgaDdc ? 1 : reg == kGpioDviDdc ? 0 : reg == kGpioCrt2Ddc ? 2 : -1;
  } else if (c.is(Family::R300) || c.is(Family::R350)) {
    value = reg == kGpioVgaDdc ? 0 : reg == kGpioDviDdc ? 2 : -1;
  } else if (c.is(Family::RV350) || c.is(Family::RV380) || c.is(Family::R420) || c.is(Family::R423) || c.is(Family::RV410) ||
             c.is(Family::RS400) || c.is(Family::RS480)) {
    value = reg == kGpioVgaDdc ? 0 : reg == kGpioDviDdc ? 1 : reg == kGpioMonid ? 2 : -1;
  }
  if (value < 0) [[unlikely]] return false;
  *select = static_cast<uint32_t>(value);
  return true;
}

uint32_t i2c_prescale(const AmdRadeonChip& c, uint32_t sclk) {
  const bool sixty = r100_class(c) || c.is(Family::R200) || c.is(Family::RV250) || c.is(Family::RV280) || c.is(Family::R300) ||
                     c.is(Family::R350) || c.is(Family::RV350);
  if (sixty) {
    const uint32_t nm = sclk * 10 / (60 * 4);
    uint32_t loop = 1;
    while (loop < 254 && nm / loop >= loop) ++loop;
    const uint32_t n = (loop - 1) & 0xff, m = (loop - 2) & 0xff;
    return m | n << 8;
  }
  const bool one_two_eight = c.is(Family::RV380) || c.is(Family::RS400) || c.is(Family::RS480) || c.is(Family::R420) ||
                             c.is(Family::R423) || c.is(Family::RV410) || c.is(Family::RV515) || c.is(Family::RV530) ||
                             c.is(Family::RV560) || c.is(Family::RV570) || c.is(Family::R580);
  if (one_two_eight) return ((sclk * 10 / (4 * 128 * 100) + 1) << 8) + 128;
  if (c.is(Family::R520)) return (127u << 8) + sclk * 10 / (4 * 127 * 50);
  return 0;
}

I2cMethod choose_i2c_method(const AmdRadeonChip& c, const RadeonI2cLines& lines, bool hw_i2c_enabled, bool* exists) {
  *exists = true;
  if (lines.mm_i2c) {
    *exists = hw_i2c_enabled;
    return I2cMethod::I2cCntl;
  }
  if (!hw_i2c_enabled || !lines.hw_capable) return I2cMethod::BitBang;
  if (c.legacy_display()) return I2cMethod::I2cCntl;
  if (c.at_least(Family::RV515) && c.before(Family::R600)) return I2cMethod::DcI2c;
  if (c.dce3()) return I2cMethod::AtomTable;
  return I2cMethod::BitBang;   // RS600, RS690, RS740, R600 to RV670: no hardware method
}

// --- Bit-banged transfer.

void AmdRadeonBitBangI2c::set_line(uint32_t reg, uint32_t mask, bool high) {
  AmdRadeonRegisterAccess& a = device_.access();
  const uint32_t value = a.read(reg) & ~mask;
  a.write(reg, high ? value : value | mask);   // the output enable pulls the line low; released, the pull-up makes it high
}

bool AmdRadeonBitBangI2c::get_line(uint32_t reg, uint32_t mask) { return (device_.access().read(reg) & mask) != 0; }

void AmdRadeonBitBangI2c::delay() { device_.access().time().delay_us(kHalfPeriodUs); }

bool AmdRadeonBitBangI2c::scl_high() {
  set_line(lines_.en_clk_reg, lines_.en_clk, true);
  driver::ITimeSource& time = device_.access().time();
  const uint64_t start = time.now_us();
  while (!get_line(lines_.y_clk_reg, lines_.y_clk)) {
    if (time.now_us() - start >= kStretchTimeoutUs) [[unlikely]] {
      if (!stretched_out_) ++stretch_timeouts_;
      stretched_out_ = true;
      return false;
    }
    time.delay_us(1);
  }
  delay();
  return true;
}

void AmdRadeonBitBangI2c::pre_xfer() {
  AmdRadeonRegisterAccess& a = device_.access();
  const AmdRadeonChip& chip = a.chip();
  if (lines_.hw_capable && chip.at_least(Family::R200) && chip.legacy_display()) {
    // The hardware engine shares these pins: reset it with the other DDC pair selected, so it lets go of them.
    const uint32_t shared = chip.at_least(Family::RV350) ? kGpioMonid
                            : (chip.is(Family::R300) || chip.is(Family::R350)) ? kGpioDviDdc
                                                                              : kGpioCrt2Ddc;
    const uint32_t select = lines_.a_clk_reg == shared ? kSelDdc1 : kSelDdc3;
    kernel::ScopedMutex guard(device_.hw_lock());
    a.write(kDviI2cCntl0, kI2cSoftRst | select << kPinSelShift);
  }
  if (chip.dce3() && lines_.hw_capable) a.update(lines_.mask_clk_reg, 1u << 16, 0);   // the pads to DDC mode
  a.update(lines_.a_clk_reg, lines_.a_clk, 0);
  a.update(lines_.a_data_reg, lines_.a_data, 0);
  a.update(lines_.en_clk_reg, lines_.en_clk, 0);
  a.update(lines_.en_data_reg, lines_.en_data, 0);
  a.update(lines_.mask_clk_reg, lines_.mask_clk, lines_.mask_clk);
  (void)a.read(lines_.mask_clk_reg);
  a.update(lines_.mask_data_reg, lines_.mask_data, lines_.mask_data);
  (void)a.read(lines_.mask_data_reg);
}

void AmdRadeonBitBangI2c::post_xfer() {
  AmdRadeonRegisterAccess& a = device_.access();
  a.update(lines_.mask_clk_reg, lines_.mask_clk, 0);
  (void)a.read(lines_.mask_clk_reg);
  a.update(lines_.mask_data_reg, lines_.mask_data, 0);
  (void)a.read(lines_.mask_data_reg);
}

void AmdRadeonBitBangI2c::start() {
  sda(false);
  delay();
  scl_low();
  delay();
}

void AmdRadeonBitBangI2c::repeated_start() {
  sda(true);
  (void)scl_high();
  sda(false);
  delay();
  scl_low();
  delay();
}

void AmdRadeonBitBangI2c::stop() {
  sda(false);
  delay();
  (void)scl_high();
  sda(true);
  delay();
}

bool AmdRadeonBitBangI2c::send_byte(uint8_t value) {
  for (int32_t bit = 7; bit >= 0; --bit) {
    sda(((value >> bit) & 1) != 0);
    delay();
    if (!scl_high()) [[unlikely]] return false;
    scl_low();
  }
  sda(true);
  delay();
  if (!scl_high()) [[unlikely]] return false;
  const bool acknowledged = !get_line(lines_.y_data_reg, lines_.y_data);
  scl_low();
  return acknowledged;
}

bool AmdRadeonBitBangI2c::receive_byte(bool acknowledge, uint8_t* out) {
  sda(true);
  uint8_t value = 0;
  for (uint32_t bit = 0; bit < 8; ++bit) {
    delay();
    if (!scl_high()) [[unlikely]] return false;
    value = static_cast<uint8_t>(value << 1 | (get_line(lines_.y_data_reg, lines_.y_data) ? 1 : 0));
    scl_low();
  }
  sda(!acknowledge);
  delay();
  if (!scl_high()) [[unlikely]] return false;
  scl_low();
  sda(true);
  *out = value;
  return true;
}

bool AmdRadeonBitBangI2c::transfer(ArrayView<Message> messages) {
  if (!lines_.valid || lines_.mm_i2c) [[unlikely]] return false;
  if (messages.size() == 0) return true;
  kernel::ScopedMutex guard(lock_);
  stretched_out_ = false;
  pre_xfer();
  bool ok = true;
  bool first = true;
  for (const Message& m : messages) {
    if (first) {
      start();
    } else {
      repeated_start();
    }
    first = false;
    if (!send_byte(static_cast<uint8_t>((m.address & 0x7f) << 1 | (m.read ? 1 : 0)))) [[unlikely]] {
      ok = false;
      break;
    }
    if (m.read) {
      for (uint64_t i = 0; ok && i < m.data.size(); ++i) {
        uint8_t byte = 0;
        ok = receive_byte(i + 1 < m.data.size(), &byte);
        if (ok) m.data[i] = byte;
      }
    } else {
      for (const uint8_t byte : m.data) {
        if (!send_byte(byte)) [[unlikely]] {
          ok = false;
          break;
        }
      }
    }
    if (!ok) break;
  }
  stop();
  post_xfer();
  return ok && !stretched_out_;
}

// --- 10.1: I2C_CNTL engine.

bool AmdRadeonI2cCntlEngine::poll() {
  AmdRadeonRegisterAccess& a = device_.access();
  uint32_t value = 0;
  for (uint32_t i = 0; i < kPolls; ++i) {
    a.time().delay_us(kPollUs);
    value = a.read(cntl0_);
    if ((value & kI2cGo) != 0) continue;
    if ((value & kI2cDone) != 0) return true;
    a.write(cntl0_, value | kI2cAbort);
    return false;
  }
  ++timeouts_;   // GO never cleared: a time-out (the reference goes on as if the byte had completed)
  a.write(cntl0_, value | kI2cAbort);
  return false;
}

bool AmdRadeonI2cCntlEngine::run(uint32_t start_word, uint32_t address_byte, bool receive, uint8_t write_byte, uint8_t* read_byte) {
  AmdRadeonRegisterAccess& a = device_.access();
  a.write(cntl0_, kI2cReset);
  a.write(data_, address_byte);
  if (!receive) a.write(data_, write_byte);
  a.write(cntl1_, 1u | 1u << 4 | kI2cEn | kTimeLimit << 24);
  a.write(cntl0_, start_word | (receive ? kI2cReceive : 0));
  if (!poll()) [[unlikely]] return false;
  if (receive) *read_byte = static_cast<uint8_t>(a.read(data_) & 0xff);
  return true;
}

bool AmdRadeonI2cCntlEngine::transfer(ArrayView<Message> messages) {
  AmdRadeonRegisterAccess& a = device_.access();
  const AmdRadeonChip& chip = a.chip();
  uint32_t pin = 0;
  if (!chip.legacy_display() && !(chip.at_least(Family::RV515) && chip.before(Family::R600))) [[unlikely]] return false;
  if (!mm_ && !legacy_pin_select(chip, gpio_reg_, &pin)) [[unlikely]] return false;
  if (messages.size() == 0) return true;
  kernel::ScopedMutex guard(device_.hw_lock());
  ClockLock clocks(device_.clock());
  set_busy(device_, true);
  cntl0_ = mm_ ? kI2cCntl0 : kDviI2cCntl0;
  cntl1_ = mm_ ? kI2cCntl1 : kDviI2cCntl1;
  data_ = mm_ ? kI2cData : kDviI2cData;
  const uint32_t sclk = device_.clock() != nullptr ? device_.clock()->engine_clock() : 0;
  start_ = i2c_prescale(chip, sclk) << 16 | kI2cDriveEn | kI2cStart | kI2cStop | kI2cGo | (mm_ ? 0 : pin << kPinSelShift);

  bool ok = true;
  if (messages.size() == 1 && messages[0].data.size() == 0) {
    ok = run(start_, (messages[0].address & 0x7fu) << 1, false, 0, nullptr);
  } else {
    for (const Message& m : messages) {
      const uint32_t address = (m.address & 0x7fu) << 1;
      for (uint64_t i = 0; ok && i < m.data.size(); ++i) {
        if (m.read) {
          uint8_t byte = 0;
          ok = run(start_, address | 1, true, 0, &byte);
          if (ok) m.data[i] = byte;
        } else {
          ok = run(start_, address, false, m.data[i], nullptr);
        }
      }
      if (!ok) break;
    }
  }
  a.write(cntl0_, 0);
  a.write(cntl1_, 0);
  a.write(cntl0_, kI2cReset);
  set_busy(device_, false);
  return ok;
}

// --- 10.2: DC_I2C engine.

bool AmdRadeonDcI2cEngine::pin_of(const RadeonI2cLines& lines, uint32_t* pin) {
  if (!lines.valid || lines.mm_i2c) [[unlikely]] return false;
  switch (lines.mask_clk_reg) {
    case kDcDdc1Mask: *pin = 0; return true;
    case kDcDdc2Mask: *pin = 1; return true;
    case kDcDdc3Mask: *pin = 2; return true;
    default: return false;
  }
}

void AmdRadeonDcI2cEngine::clear_and_reset() {
  AmdRadeonRegisterAccess& a = device_.access();
  a.write(kDcI2cStatus1, kDcDone | kDcNack | kDcHalt);
  a.write(kDcI2cReset, kDcSoftReset);
  a.time().delay_us(1);
  a.write(kDcI2cReset, 0);
}

bool AmdRadeonDcI2cEngine::go_and_poll(uint32_t control1) {
  AmdRadeonRegisterAccess& a = device_.access();
  a.write(kDcI2cControl1, control1);
  a.write(kDcI2cStatus1, kDcGo);
  for (uint32_t i = 0; i < kPolls; ++i) {
    a.time().delay_us(kPollUs);
    const uint32_t status = a.read(kDcI2cStatus1);
    if ((status & kDcGo) != 0) continue;
    if ((status & kDcDone) != 0) return true;
    break;
  }
  a.write(kDcI2cReset, kDcAbort);
  return false;
}

bool AmdRadeonDcI2cEngine::transfer(ArrayView<Message> messages) {
  AmdRadeonRegisterAccess& a = device_.access();
  const AmdRadeonChip& chip = a.chip();
  uint32_t pin = 0;
  if (!(chip.at_least(Family::RV515) && chip.before(Family::R600)) || !pin_of(lines_, &pin)) [[unlikely]] return false;
  if (messages.size() == 0) return true;
  kernel::ScopedMutex guard(device_.hw_lock());
  ClockLock clocks(device_.clock());

  // Step 1: the pads away from software, busy flag, the pad hand-over bit.
  const uint32_t regs[3][2] = {{lines_.mask_clk_reg, lines_.mask_data_reg}, {lines_.a_clk_reg, lines_.a_data_reg},
                               {lines_.en_clk_reg, lines_.en_data_reg}};
  const uint32_t masks[3][2] = {{lines_.mask_clk, lines_.mask_data}, {lines_.a_clk, lines_.a_data}, {lines_.en_clk, lines_.en_data}};
  for (uint32_t i = 0; i < 3; ++i) {
    for (uint32_t j = 0; j < 2; ++j) {
      a.update(regs[i][j], masks[i][j], 0);
      (void)a.read(regs[i][j]);
    }
  }
  set_busy(device_, true);
  const uint32_t saved_control1 = a.read(kDcI2cControl1);
  const uint32_t saved_handover = a.read(kDcPadHandover);
  a.write(kDcPadHandover, saved_handover | 1);

  // Step 2: arbitration.
  bool ok = false;
  a.write(kDcI2cArbitration, kDcSwWants);
  for (uint32_t i = 0; i < kArbitrationPolls; ++i) {
    if ((a.read(kDcI2cArbitration) & kDcSwCan) != 0) {
      ok = true;
      break;
    }
    a.time().delay_us(kArbitrationPollUs);
  }
  if (!ok) [[unlikely]] {
    ++busy_;
  } else {
    const uint32_t control = kDcStart | kDcStop | kDcEn | pin << 16;
    const uint32_t sclk = device_.clock() != nullptr ? device_.clock()->engine_clock() : 0;
    prescale_ = i2c_prescale(chip, sclk);
    if (messages.size() == 1 && messages[0].data.size() == 0) {
      clear_and_reset();
      a.write(kDcI2cData, (messages[0].address & 0x7fu) << 1);
      a.write(kDcI2cData, 0);
      a.write(kDcI2cControl3, 48u << 24);
      a.write(kDcI2cControl2, 1u | 1u << 8 | prescale_ << 16);
      ok = go_and_poll(control);
    } else {
      for (const Message& m : messages) {
        const uint32_t address = (m.address & 0x7fu) << 1;
        uint64_t done = 0;
        while (ok && done < m.data.size()) {
          const uint64_t left = m.data.size() - done;
          const uint32_t count = static_cast<uint32_t>(left < kChunk ? left : kChunk);
          clear_and_reset();
          a.write(kDcI2cData, m.read ? address | 1 : address);
          if (!m.read) {
            for (uint32_t i = 0; i < count; ++i) a.write(kDcI2cData, m.data[done + i]);
          }
          a.write(kDcI2cControl3, 48u << 24);
          a.write(kDcI2cControl2, 1u | count << 8 | prescale_ << 16);
          ok = go_and_poll(m.read ? control | kDcReceive : control);
          if (ok && m.read) {
            for (uint32_t i = 0; i < count; ++i) m.data[done + i] = static_cast<uint8_t>(a.read(kDcI2cData) & 0xff);
          }
          done += count;
        }
        if (!ok) break;
      }
    }
  }

  // Step 7.
  clear_and_reset();
  a.write(kDcI2cArbitration, kDcSwDone);
  a.write(kDcI2cControl1, saved_control1);
  a.write(kDcPadHandover, saved_handover);
  set_busy(device_, false);
  return ok;
}

// --- DDC router.

namespace {
bool expander_read(II2cBus& bus, uint8_t address, uint8_t reg, uint8_t* value) {
  uint8_t out[1] = {reg};
  uint8_t in[1] = {0};
  II2cBus::Message messages[2];
  messages[0].address = address, messages[0].read = false, messages[0].data = ByteView(out, 1);
  messages[1].address = address, messages[1].read = true, messages[1].data = ByteView(in, 1);
  if (!bus.transfer(ArrayView<II2cBus::Message>(messages, 2))) [[unlikely]] return false;
  *value = in[0];
  return true;
}

bool expander_write(II2cBus& bus, uint8_t address, uint8_t reg, uint8_t value) {
  uint8_t out[2] = {reg, value};
  II2cBus::Message message;
  message.address = address, message.read = false, message.data = ByteView(out, 2);
  return bus.transfer(ArrayView<II2cBus::Message>(&message, 1));
}
}  // namespace

bool ddc_router_select(II2cBus& bus, const DdcRouter& router, bool clock_data_path) {
  const bool valid = router.valid && (clock_data_path ? router.cd_valid : router.ddc_valid);
  if (!valid) [[unlikely]] return false;
  const uint8_t pins = clock_data_path ? router.cd_mux_pins : router.ddc_mux_pins;
  const uint8_t state = clock_data_path ? router.cd_mux_state : router.ddc_mux_state;
  uint8_t value = 0;
  if (!expander_read(bus, router.address, 3, &value)) [[unlikely]] return false;
  if (!expander_write(bus, router.address, 3, static_cast<uint8_t>(value & ~pins))) [[unlikely]] return false;
  if (!expander_read(bus, router.address, 1, &value)) [[unlikely]] return false;
  return expander_write(bus, router.address, 1, static_cast<uint8_t>((value & ~pins) | state));
}

// --- COMBIOS scripts' I2C.

bool AmdRadeonCombiosI2cBuses::write_register(const CombiosI2cBus& bus, uint8_t slave, uint8_t reg, uint8_t value) {
  const AmdRadeonChip& chip = device_.access().chip();
  const RadeonI2cLines lines = i2c_lines_of(bus, bus.kind == CombiosI2cBus::Kind::Gpio && legacy_hw_capable(chip, bus.a_reg));
  if (!lines.valid) [[unlikely]] return false;
  bool exists = false;
  const I2cMethod method = choose_i2c_method(chip, lines, hw_i2c_, &exists);
  if (!exists) [[unlikely]] return false;
  uint8_t out[2] = {reg, value};
  II2cBus::Message message;
  message.address = slave, message.read = false, message.data = ByteView(out, 2);
  const ArrayView<II2cBus::Message> messages(&message, 1);
  if (method == I2cMethod::I2cCntl) {
    AmdRadeonI2cCntlEngine engine(device_, lines.mm_i2c, bus.a_reg);
    return engine.transfer(messages);
  }
  AmdRadeonBitBangI2c bitbang(device_, lines);
  return bitbang.transfer(messages);
}

}  // namespace hardware::amd_radeon
