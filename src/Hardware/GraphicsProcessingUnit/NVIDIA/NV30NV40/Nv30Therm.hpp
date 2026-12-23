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

// Temperature of an NV30/NV40-family board (docs/Hardware/Nvidia/NV30NV40.md section 15, "Thermal sensor (Curie)" and "External thermal
// and fan chips (I2C)"; NV30NV40.I2cDevices.md section 5):
//   - Nv30OnDieSensor: the PBUS sensor of the NV43 (8-bit) and G70 (14-bit) layouts: the set-up of the Linux driver, the raw value, the
//     VBIOS calibration (VideoBios's sensor_temperature), the alarm and range thresholds in raw units, and the decode of the PBUS thermal
//     interrupt bits (which nv30_pbus_interrupt acknowledges);
//   - Nv30ExternalSensor: the probe of the DCB external-device entry and then the fixed list of the companion on the primary I2C bus,
//     the identification of every listed part, and the remote-diode (GPU) temperature of each, through the INv30Smbus interface; plus
//     the ADT7473 and LM63 tachometers and the ADT7473 manual PWM.
//
// Temperatures are in millidegrees Celsius. Nothing here is synchronized: the owner (the power thread of the driver) serializes calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"

namespace hardware::nv_nv30 {

// ---- On-die sensor (section 15) ----

// Section 15: wait 20 ms after the set-up before the first reading.
inline constexpr uint64_t kNv30ThermSettleUs = 20'000;

struct Nv30ThermalEvents {
  bool alarm = false;        // PBUS INTR bit 16: SENSOR_RAW > ALARM_HIGH (level: it fires again until the threshold moves)
  bool below_low = false;    // bit 17: dropped below TEMP_RANGE LOW
  bool above_high = false;   // bit 18: rose above TEMP_RANGE HIGH
};
// The thermal bits of a PBUS report (Nv30PbusReport::thermal).
Nv30ThermalEvents nv30_thermal_events(uint32_t pbus_thermal_bits);

class Nv30OnDieSensor {
 public:
  Nv30OnDieSensor(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv30Chip& chip) : bar0_(bar0), time_(time), chip_(chip) {}

  bool present() const { return chip_.therm != Nv30ThermLayout::None; }
  // The largest raw value of the layout: 0xff (NV43) or 0x3fff (G70).
  uint32_t raw_max() const { return chip_.therm == Nv30ThermLayout::G70 ? 0x3fffu : 0xffu; }

  // The table's set-up: NV43 layout 0x0015b0 = 0xff; G70 layout clear 0x0015b8 bit 31, then 0x0015b0 = 0x80003fff. Then 20 ms.
  // Unsupported without a sensor.
  [[nodiscard]] Nv30Status setup();
  // 0x0015b4 & 0xff / & 0x3fff. Unsupported without a sensor, NoDevice when BAR0 reads all-ones.
  [[nodiscard]] Nv30Status read_raw(uint32_t* raw);
  // The calibrated temperature (whole degrees, the VBIOS formula, negative results as 0). Unsupported without a sensor or when any of the
  // four calibration values is 0 (section 15: report no temperature).
  [[nodiscard]] Nv30Status read_celsius(const nv_vbios::NvVbiosThermalSensor& calibration, int32_t* celsius);
  // The smallest raw value whose calibrated temperature is at least `celsius` (raw_max() when none reaches it). Unsupported for an
  // uncalibrated sensor or a calibration whose slope is negative (the formula is then not monotonic and has no inverse).
  [[nodiscard]] Nv30Status raw_for_celsius(const nv_vbios::NvVbiosThermalSensor& calibration, int32_t celsius, uint32_t* raw) const;
  // ALARM_HIGH = raw(alarm_c) (with ALARM_INTR_EN, bit 28, on the NV43 layout; ENABLE kept on the G70 layout), TEMP_RANGE LOW = raw(low_c)
  // and HIGH = raw(high_c); the sensor offset field of CFG0 is kept. BadArgument when low_c > high_c.
  [[nodiscard]] Nv30Status program_thresholds(const nv_vbios::NvVbiosThermalSensor& calibration, int32_t alarm_c, int32_t low_c, int32_t high_c);
  // Moves ALARM_HIGH to the top of the range so the level-triggered alarm stops firing (the caller acts on it first).
  [[nodiscard]] Nv30Status quiet_alarm();

 private:
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  const Nv30Chip& chip_;
};

// ---- External chips (section 15 and the I2cDevices companion, section 5) ----

// SMBus byte transfers on the primary I2C bus.
class INv30Smbus {
 public:
  // Writes `reg`, then (repeated start) reads one byte.
  [[nodiscard]] virtual nv_vbios::NvVbiosI2cStatus read_byte(uint8_t address7, uint8_t reg, uint8_t* value) = 0;
  // Writes `reg` and `value`.
  [[nodiscard]] virtual nv_vbios::NvVbiosI2cStatus write_byte(uint8_t address7, uint8_t reg, uint8_t value) = 0;
  // The bit-bang half period of the following transfers in microseconds; 0 = the bus's standard timing.
  virtual void set_half_period_us(uint32_t us) = 0;

 protected:
  ~INv30Smbus() = default;
};

// A bus that also carries the display devices of section 12 ("External I2C devices"): the SiI 164 dual-link partner is found with an
// address-only write.
class INv30I2cBus : public INv30Smbus {
 public:
  // START, the address with the write bit, STOP: Ok when the address byte was acknowledged.
  [[nodiscard]] virtual nv_vbios::NvVbiosI2cStatus probe(uint8_t address7) = 0;

 protected:
  ~INv30I2cBus() = default;
};

enum class Nv30ExternalKind : uint8_t { None, W83l785ts, W83781d, Adt7473, F75375, Lm99, Lm90, Adm1021, Lm63 };
constexpr const char* nv30_external_kind_name(Nv30ExternalKind kind) {
  switch (kind) {
    case Nv30ExternalKind::None: return "none";
    case Nv30ExternalKind::W83l785ts: return "w83l785ts";
    case Nv30ExternalKind::W83781d: return "w83781d";
    case Nv30ExternalKind::Adt7473: return "adt7473";
    case Nv30ExternalKind::F75375: return "f75375";
    case Nv30ExternalKind::Lm99: return "lm99";
    case Nv30ExternalKind::Lm90: return "lm90";
    case Nv30ExternalKind::Adm1021: return "adm1021";
    case Nv30ExternalKind::Lm63: return "lm63";
  }
  return "unknown";
}

struct Nv30ExternalProbe {
  Nv30ExternalKind kind;
  uint8_t address7;
  uint32_t half_period_us;   // 0: the standard timing
};
// The companion's fixed list (section 5.1), in probe order.
inline constexpr Nv30ExternalProbe kNv30ExternalProbes[] = {
    {Nv30ExternalKind::W83l785ts, 0x2d, 0}, {Nv30ExternalKind::W83781d, 0x2d, 0}, {Nv30ExternalKind::Adt7473, 0x2e, 40},
    {Nv30ExternalKind::Adt7473, 0x2d, 40},  {Nv30ExternalKind::Adt7473, 0x2c, 40}, {Nv30ExternalKind::F75375, 0x2e, 0},
    {Nv30ExternalKind::Lm99, 0x4c, 0},      {Nv30ExternalKind::Lm90, 0x4c, 0},     {Nv30ExternalKind::Lm90, 0x4d, 0},
    {Nv30ExternalKind::Adm1021, 0x18, 0},   {Nv30ExternalKind::Adm1021, 0x19, 0},  {Nv30ExternalKind::Adm1021, 0x1a, 0},
    {Nv30ExternalKind::Adm1021, 0x29, 0},   {Nv30ExternalKind::Adm1021, 0x2a, 0},  {Nv30ExternalKind::Adm1021, 0x2b, 0},
    {Nv30ExternalKind::Adm1021, 0x4c, 0},   {Nv30ExternalKind::Adm1021, 0x4d, 0},  {Nv30ExternalKind::Adm1021, 0x4e, 0},
    {Nv30ExternalKind::Lm63, 0x18, 0},      {Nv30ExternalKind::Lm63, 0x4e, 0},
};
// The extdev-table entries probed before the list: LM89 as lm90, ADT7473 at a 20 us half period.
inline constexpr uint32_t kNv30ExtdevAdt7473HalfPeriodUs = 20;

// The facts the identification found that the temperature reading needs.
struct Nv30ExternalDevice {
  Nv30ExternalKind kind = Nv30ExternalKind::None;
  uint8_t address7 = 0;
  uint32_t half_period_us = 0;
  uint8_t manufacturer = 0, chip_id = 0;    // LM90 family and LM63: 0xfe / 0xff
  bool add_16 = false;                      // LM99 / LM89: the remote channel reads 16 degrees low
  bool extended_range = false;              // ADT7461-type with CONFIG1 bit 2: offset-64 format
  bool adt7473_twos_complement = false;     // ADT7473 CONFIG5 bit 0
  bool f75387 = false;                      // F75387: low bytes at 0x1a / 0x1b
  bool from_extdev = false;
  bool present() const { return kind != Nv30ExternalKind::None; }
};

class Nv30ExternalSensor {
 public:
  explicit Nv30ExternalSensor(INv30Smbus& bus) : bus_(bus) {}

  // Steps 1 to 3 of section 15: the extdev entry of type LM89 or ADT7473 (if `extdev` has one), otherwise, unless `no_probe` (DCB 4.0
  // extdev header "do not probe"), the fixed list; stops at the first device that answers register 0 and passes its identification.
  // Unsupported (and device() not present) when nothing answers. Leaves the bus at the found device's half period.
  [[nodiscard]] Nv30Status probe(const nv_vbios::NvVbiosExtdevEntry* extdev, bool no_probe);
  // Identifies `kind` at `address7` (register 0 acknowledged and the part's ID registers). True when it is that part.
  [[nodiscard]] bool identify(Nv30ExternalKind kind, uint8_t address7, uint32_t half_period_us, Nv30ExternalDevice* out);

  const Nv30ExternalDevice& device() const { return device_; }

  // The remote-diode (GPU) temperature in millidegrees, plus the VBIOS thermal table's offset constant (whole degrees). Unsupported
  // without a device; Timeout when the chip stops answering (a NACK or a stuck bus).
  [[nodiscard]] Nv30Status read_millicelsius(int32_t offset_constant_c, int32_t* millicelsius);
  // Fan tachometer 1 of an ADT7473 or the LM63 tachometer: RPM = 5 400 000 / count; 0 for a stopped fan or no reading. Unsupported on the
  // other parts.
  [[nodiscard]] Nv30Status read_fan_rpm(uint32_t* rpm);
  // ADT7473 PWM 1 under manual control (configuration 1 bits 7:5 = 7, then the duty 0 - 255 from `percent`), or back to the chip's own
  // automatic control from the remote-1 diode (bits 7:5 = 0) when `manual` is false. Unsupported on other parts, BadArgument above 100 %.
  [[nodiscard]] Nv30Status set_adt7473_pwm(bool manual, uint32_t percent);

 private:
  [[nodiscard]] bool rd(uint8_t reg, uint8_t* value);
  [[nodiscard]] bool rd_at(uint8_t address7, uint8_t reg, uint8_t* value);
  [[nodiscard]] Nv30Status read_lm90_remote(int32_t* millicelsius);

  INv30Smbus& bus_;
  Nv30ExternalDevice device_{};
};

}  // namespace hardware::nv_nv30
