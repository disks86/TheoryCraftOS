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

// I2C and DDC of R100 to Sea Islands (docs/Hardware/AMD/RadeonKmsCore.md 12.11 and the LegacyDisplay companion section 10): the line
// record of a DDC line (from COMBIOS or from the ATOM GPIO_I2C_Info table), the bit-banged transfer with its per-generation
// pre-transfer steps, the R100-to-R580 I2C_CNTL engine with its prescale and pin-select tables, the R500 DC_I2C engine with its
// arbitration, the choice between them, the DDC router, and an IAmdRadeonCombiosI2c over these buses for the COMBIOS scripts.
//
// Every bus is an II2cBus (the interface the existing EDID reader i2c_edid::read takes). A transfer holds the bus's own lock; the
// hardware engines also hold the device's hardware-I2C lock and the caller's clock lock (the engine clock must not change during a
// transfer, 10.1 step 1), and mark the ATOM BIOS scratch busy flag. Waits go to the access's time source. The ATOM
// ProcessI2cChannelTransaction method (DCE3 and later) is not here: it is a table call (checklist G22b).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombiosScripts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

// 12.11: the eight registers and masks of a DDC line (byte offsets).
struct RadeonI2cLines {
  uint32_t mask_clk_reg = 0, mask_data_reg = 0, a_clk_reg = 0, a_data_reg = 0, en_clk_reg = 0, en_data_reg = 0, y_clk_reg = 0,
           y_data_reg = 0;
  uint32_t mask_clk = 0, mask_data = 0, a_clk = 0, a_data = 0, en_clk = 0, en_data = 0, y_clk = 0, y_data = 0;
  bool valid = false;
  bool hw_capable = false;   // the hardware engine may drive (and so shares) these pins
  bool mm_i2c = false;       // the "MM" bus: only the I2C_CNTL engine at 0x90
  uint8_t id = 0;
};
// A COMBIOS bus; `hw_capable` from legacy_hw_capable() for the line's register.
RadeonI2cLines i2c_lines_of(const CombiosI2cBus& bus, bool hw_capable);
// An ATOM GPIO_I2C_Info entry (its registers are dword indexes).
RadeonI2cLines i2c_lines_of(const AtomI2c::Bus& bus);

// 10.1: whether the COMBIOS code lets the I2C_CNTL engine use a DDC GPIO register (0x60, 0x64, 0x68, 0x6c) on this chip.
bool legacy_hw_capable(const AmdRadeonChip& chip, uint32_t gpio_reg);
// 10.1: the pin select (bits 4:3 of DVI_I2C_CNTL_0) of a DDC GPIO register; false when the engine cannot reach it.
[[nodiscard]] bool legacy_pin_select(const AmdRadeonChip& chip, uint32_t gpio_reg, uint32_t* select);
// 10.1: the prescale from the engine clock (10 kHz); 0 for families that define none.
uint32_t i2c_prescale(const AmdRadeonChip& chip, uint32_t engine_clock);

// 12.11: which method a line uses. `exists` is false for the MM bus when hardware I2C is off (the driver creates no bus).
enum class I2cMethod : uint8_t { BitBang, I2cCntl, DcI2c, AtomTable };
I2cMethod choose_i2c_method(const AmdRadeonChip& chip, const RadeonI2cLines& lines, bool hw_i2c_enabled, bool* exists);

// What the hardware engines need from the device: the current engine clock and a lock that keeps it from changing.
class IAmdRadeonI2cClock {
 public:
  virtual uint32_t engine_clock() = 0;   // 10 kHz
  virtual void lock_clocks() = 0;
  virtual void unlock_clocks() = 0;

 protected:
  IAmdRadeonI2cClock() = default;
  ~IAmdRadeonI2cClock() = default;
};

// One per device: what all its buses share.
class AmdRadeonI2cDevice {
 public:
  // `scratch` and `clock` may be null (a COMBIOS board: no busy flag; no power management: the clock never changes, prescale 0).
  AmdRadeonI2cDevice(AmdRadeonRegisterAccess& access, AmdRadeonBiosScratch* scratch, IAmdRadeonI2cClock* clock)
      : access_(access), scratch_(scratch), clock_(clock) {}
  AmdRadeonRegisterAccess& access() { return access_; }
  AmdRadeonBiosScratch* scratch() { return scratch_; }
  IAmdRadeonI2cClock* clock() { return clock_; }
  kernel::Mutex& hw_lock() { return hw_lock_; }

 private:
  AmdRadeonRegisterAccess& access_;
  AmdRadeonBiosScratch* scratch_;
  IAmdRadeonI2cClock* clock_;
  kernel::Mutex hw_lock_;   // the hardware engines and the bit-bang pre-transfer engine reset
};

// 12.11: the bit-banged transfer (half period 10 us, clock stretching limit 2200 us). Messages follow each other with a repeated start;
// the transfer ends with a stop, also when it fails. A message that is not acknowledged fails the transfer.
class AmdRadeonBitBangI2c final : public II2cBus {
 public:
  static constexpr uint32_t kHalfPeriodUs = 10;
  static constexpr uint32_t kStretchTimeoutUs = 2200;
  AmdRadeonBitBangI2c(AmdRadeonI2cDevice& device, const RadeonI2cLines& lines) : device_(device), lines_(lines) {}
  bool transfer(ArrayView<Message> messages) override;
  uint32_t stretch_timeouts() const { return stretch_timeouts_; }

 private:
  void pre_xfer();
  void post_xfer();
  void set_line(uint32_t reg, uint32_t mask, bool high);
  bool get_line(uint32_t reg, uint32_t mask);
  void scl_low() { set_line(lines_.en_clk_reg, lines_.en_clk, false); }
  void sda(bool high) { set_line(lines_.en_data_reg, lines_.en_data, high); }
  bool scl_high();
  void delay();
  void start();
  void repeated_start();
  void stop();
  bool send_byte(uint8_t value);
  bool receive_byte(bool acknowledge, uint8_t* out);

  AmdRadeonI2cDevice& device_;
  RadeonI2cLines lines_;
  kernel::Mutex lock_;
  bool stretched_out_ = false;
  uint32_t stretch_timeouts_ = 0;
};

// 10.1: the I2C_CNTL engine on the MM bus (`mm`) or on a DDC GPIO register (through DVI_I2C_CNTL with the pin select).
class AmdRadeonI2cCntlEngine final : public II2cBus {
 public:
  static constexpr uint32_t kPolls = 32;
  static constexpr uint32_t kPollUs = 10;
  static constexpr uint32_t kTimeLimit = 48;
  AmdRadeonI2cCntlEngine(AmdRadeonI2cDevice& device, bool mm, uint32_t gpio_reg) : device_(device), mm_(mm), gpio_reg_(gpio_reg) {}
  bool transfer(ArrayView<Message> messages) override;
  uint32_t timeouts() const { return timeouts_; }

 private:
  bool run(uint32_t start_word, uint32_t data_reg_value, bool receive, uint8_t write_byte, uint8_t* read_byte);
  bool poll();

  AmdRadeonI2cDevice& device_;
  bool mm_;
  uint32_t gpio_reg_;
  uint32_t cntl0_ = 0, cntl1_ = 0, data_ = 0, start_ = 0;
  uint32_t timeouts_ = 0;
};

// 10.2: the R500 DC_I2C engine on DDC1, DDC2 or DDC3 (the line whose clock mask register is 0x7e40, 0x7e50 or 0x7e60).
class AmdRadeonDcI2cEngine final : public II2cBus {
 public:
  static constexpr uint32_t kArbitrationPolls = 50, kArbitrationPollUs = 1;
  static constexpr uint32_t kPolls = 200, kPollUs = 50;
  static constexpr uint32_t kChunk = 15;
  AmdRadeonDcI2cEngine(AmdRadeonI2cDevice& device, const RadeonI2cLines& lines) : device_(device), lines_(lines) {}
  bool transfer(ArrayView<Message> messages) override;
  // DDC1, DDC2, DDC3 = 0, 1, 2; false for a line the engine cannot drive.
  [[nodiscard]] static bool pin_of(const RadeonI2cLines& lines, uint32_t* pin);
  uint32_t busy_refusals() const { return busy_; }

 private:
  void clear_and_reset();
  bool go_and_poll(uint32_t control1);

  AmdRadeonI2cDevice& device_;
  RadeonI2cLines lines_;
  uint32_t prescale_ = 0;
  uint32_t busy_ = 0;
};

// 12.11: the DDC router, an I2C GPIO expander that switches a shared DDC or clock/data pair between connectors.
struct DdcRouter {
  bool valid = false;
  uint8_t address = 0;          // 7-bit
  bool ddc_valid = false, cd_valid = false;
  uint8_t ddc_mux_pins = 0, ddc_mux_state = 0;   // the DDC path
  uint8_t cd_mux_pins = 0, cd_mux_state = 0;     // the clock/data path
};
// Register 3 (direction): the mux pins made outputs (their bits cleared); register 1 (output): the pins set to the state. False when a
// transfer fails or the path is not valid.
[[nodiscard]] bool ddc_router_select(II2cBus& bus, const DdcRouter& router, bool clock_data_path);

// IAmdRadeonCombiosI2c over the device's buses: a GPIO bus by the method choose_i2c_method gives it (bit-banged, or the I2C_CNTL
// engine on a hardware-capable line with hardware I2C on), the MM bus through the I2C_CNTL engine (no bus, so a failed write, when
// hardware I2C is off).
class AmdRadeonCombiosI2cBuses final : public IAmdRadeonCombiosI2c {
 public:
  AmdRadeonCombiosI2cBuses(AmdRadeonI2cDevice& device, bool hw_i2c_enabled) : device_(device), hw_i2c_(hw_i2c_enabled) {}
  [[nodiscard]] bool write_register(const CombiosI2cBus& bus, uint8_t slave, uint8_t reg, uint8_t value) override;

 private:
  AmdRadeonI2cDevice& device_;
  bool hw_i2c_;
};

}  // namespace hardware::amd_radeon
