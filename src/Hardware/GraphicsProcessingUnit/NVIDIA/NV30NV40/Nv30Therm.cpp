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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Therm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

namespace hardware::nv_nv30 {

using nv_vbios::NvVbiosI2cStatus;
using nv_vbios::NvVbiosThermalSensor;

namespace {

// Section 15 register fields.
constexpr uint32_t kNv43AlarmMask = 0x000000ff, kNv43AlarmIntrEn = 1u << 28;
constexpr uint32_t kG70AlarmMask = 0x00003fff, kG70Enable = 1u << 31, kG70Disable = 1u << 30;
constexpr uint32_t kNv43Disable = 1u << 24;
constexpr uint32_t kG70Cfg1Clear = 1u << 31;

}  // namespace

Nv30ThermalEvents nv30_thermal_events(uint32_t bits) {
  Nv30ThermalEvents e;
  e.alarm = (bits & reg::kPbusThermAlarm) != 0;
  e.below_low = (bits & reg::kPbusThermLow) != 0;
  e.above_high = (bits & reg::kPbusThermHigh) != 0;
  return e;
}

// ---- On-die sensor ----

Nv30Status Nv30OnDieSensor::setup() {
  if (!present()) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (chip_.therm == Nv30ThermLayout::G70) {
    bar0_.update32(reg::kPbusThermCfg1, kG70Cfg1Clear, 0);
    bar0_.write32(reg::kPbusThermCfg0, kG70Enable | kG70AlarmMask);
  } else {
    bar0_.write32(reg::kPbusThermCfg0, kNv43AlarmMask);
  }
  time_.delay_us(kNv30ThermSettleUs);
  return Nv30Status::Ok;
}

Nv30Status Nv30OnDieSensor::read_raw(uint32_t* raw) {
  if (!present()) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  const uint32_t status = bar0_.read32(reg::kPbusThermStatus);
  if (status == 0xffffffffu) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  *raw = status & raw_max();
  return Nv30Status::Ok;
}

Nv30Status Nv30OnDieSensor::read_celsius(const NvVbiosThermalSensor& calibration, int32_t* celsius) {
  if (!present() || !calibration.calibrated()) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  uint32_t raw = 0;
  const Nv30Status status = read_raw(&raw);
  if (status != Nv30Status::Ok) [[unlikely]] {
    return status;
  }
  int32_t c = 0;
  if (!nv_vbios::sensor_temperature(calibration, static_cast<int32_t>(raw), &c)) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  *celsius = c;
  return Nv30Status::Ok;
}

Nv30Status Nv30OnDieSensor::raw_for_celsius(const NvVbiosThermalSensor& calibration, int32_t celsius, uint32_t* raw) const {
  if (!present() || !calibration.calibrated()) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  // raw * mult / div grows with raw only when mult and div have the same sign.
  if ((calibration.slope_multiplier < 0) != (calibration.slope_divisor < 0)) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  // Binary search for the first raw value whose temperature reaches `celsius`, against the forward formula itself so that the threshold
  // and the reading agree exactly.
  uint32_t lo = 0, hi = raw_max();
  int32_t top = 0;
  if (!nv_vbios::sensor_temperature(calibration, static_cast<int32_t>(hi), &top)) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (top < celsius) {
    *raw = hi;
    return Nv30Status::Ok;
  }
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    int32_t t = 0;
    if (!nv_vbios::sensor_temperature(calibration, static_cast<int32_t>(mid), &t)) [[unlikely]] {
      return Nv30Status::Unsupported;
    }
    if (t >= celsius) hi = mid;
    else lo = mid + 1;
  }
  *raw = lo;
  return Nv30Status::Ok;
}

Nv30Status Nv30OnDieSensor::program_thresholds(const NvVbiosThermalSensor& calibration, int32_t alarm_c, int32_t low_c, int32_t high_c) {
  if (low_c > high_c) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  uint32_t alarm = 0, low = 0, high = 0;
  Nv30Status status = raw_for_celsius(calibration, alarm_c, &alarm);
  if (status == Nv30Status::Ok) status = raw_for_celsius(calibration, low_c, &low);
  if (status == Nv30Status::Ok) status = raw_for_celsius(calibration, high_c, &high);
  if (status != Nv30Status::Ok) [[unlikely]] {
    return status;
  }
  const uint32_t cfg0 = bar0_.read32(reg::kPbusThermCfg0);
  if (cfg0 == 0xffffffffu) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  if (chip_.therm == Nv30ThermLayout::G70) {
    // Keep SENSOR_OFFSET (29:16); ENABLE set, DISABLE clear.
    bar0_.write32(reg::kPbusThermCfg0, (cfg0 & 0x3fff0000u & ~kG70Disable) | kG70Enable | alarm);
    bar0_.write32(reg::kPbusThermRange, (high << 16) | low);
  } else {
    // Keep SENSOR_OFFSET (23:16); DISABLE clear, ALARM_INTR_EN set (NV43 - G70 need it for interrupt 16).
    bar0_.write32(reg::kPbusThermCfg0, (cfg0 & 0x00ff0000u & ~kNv43Disable) | kNv43AlarmIntrEn | alarm);
    bar0_.write32(reg::kPbusThermRange, (high << 8) | low);
  }
  return Nv30Status::Ok;
}

Nv30Status Nv30OnDieSensor::quiet_alarm() {
  if (!present()) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  bar0_.update32(reg::kPbusThermCfg0, raw_max(), raw_max());
  return Nv30Status::Ok;
}

// ---- External chips ----

namespace {

// LM90-family manufacturers the companion lists (section 5.2, MAN_ID).
constexpr bool lm90_manufacturer(uint8_t id) {
  switch (id) {
    case 0x01: case 0x1a: case 0x23: case 0x41: case 0x47: case 0x49: case 0x55: case 0x4d: case 0x50: case 0x5c: case 0x54: case 0xa1:
    case 0xff:
      return true;
    default:
      return false;
  }
}

// The chip IDs the companion gives for the two manufacturers it details (section 5.2, CHIP_ID): National LM86 (0x1x), LM90 (0x2x),
// LM89 / LM99 (0x3x); Analog Devices ADM1021 (0x0x), ADM1021A / ADM1023 (0x3x), ADM1032 (0x4x), ADT7461 (0x51), ADT7461A (0x57). Parts
// of the other listed manufacturers are accepted on the manufacturer alone (the companion gives no IDs for them).
constexpr bool lm90_chip(uint8_t manufacturer, uint8_t chip) {
  const uint8_t family = chip & 0xf0;
  if (manufacturer == 0x01) return family == 0x10 || family == 0x20 || family == 0x30;
  if (manufacturer == 0x41) return family == 0x00 || family == 0x30 || family == 0x40 || chip == 0x51 || chip == 0x57;
  return true;
}

}  // namespace

bool Nv30ExternalSensor::rd_at(uint8_t address7, uint8_t reg, uint8_t* value) {
  return bus_.read_byte(address7, reg, value) == NvVbiosI2cStatus::Ok;
}

bool Nv30ExternalSensor::rd(uint8_t reg, uint8_t* value) { return rd_at(device_.address7, reg, value); }

bool Nv30ExternalSensor::identify(Nv30ExternalKind kind, uint8_t address7, uint32_t half_period_us, Nv30ExternalDevice* out) {
  bus_.set_half_period_us(half_period_us);
  uint8_t r0 = 0;
  if (!rd_at(address7, 0x00, &r0)) return false;   // step 3: register 0 must be acknowledged
  Nv30ExternalDevice d;
  d.kind = kind;
  d.address7 = address7;
  d.half_period_us = half_period_us;
  switch (kind) {
    case Nv30ExternalKind::Lm99:
    case Nv30ExternalKind::Lm90:
    case Nv30ExternalKind::Adm1021: {
      uint8_t man = 0, chip = 0;
      if (!rd_at(address7, 0xfe, &man) || !rd_at(address7, 0xff, &chip)) return false;
      if (!lm90_manufacturer(man) || !lm90_chip(man, chip)) return false;
      d.manufacturer = man;
      d.chip_id = chip;
      // National LM89 / LM99 (chip 0x3x) report the remote channel 16 degrees low.
      d.add_16 = man == 0x01 && (chip & 0xf0) == 0x30;
      // ADT7461 / ADT7461A with the extended range selected (CONFIG1 bit 2).
      if (man == 0x41 && (chip == 0x51 || chip == 0x57)) {
        uint8_t config = 0;
        if (!rd_at(address7, 0x03, &config)) return false;
        d.extended_range = (config & 0x04) != 0;
      }
      break;
    }
    case Nv30ExternalKind::Lm63: {
      uint8_t man = 0, chip = 0;
      if (!rd_at(address7, 0xfe, &man) || !rd_at(address7, 0xff, &chip)) return false;
      if (man != 0x01) return false;
      const bool lm63 = chip == 0x41 && address7 == 0x4c;
      const bool lm64 = chip == 0x51 && (address7 == 0x18 || address7 == 0x4e);
      const bool lm96163 = chip == 0x49;
      if (!(lm63 || lm64 || lm96163)) return false;
      d.manufacturer = man;
      d.chip_id = chip;
      break;
    }
    case Nv30ExternalKind::Adt7473: {
      uint8_t vendor = 0, device = 0, device2 = 0, config5 = 0;
      if (!rd_at(address7, 0x3e, &vendor) || !rd_at(address7, 0x3d, &device) || !rd_at(address7, 0x3f, &device2)) return false;
      if (vendor != 0x41 || device != 0x73 || (device2 & 0xf8) != 0x68) return false;
      if (!rd_at(address7, 0x7c, &config5)) return false;
      d.adt7473_twos_complement = (config5 & 0x01) != 0;
      break;
    }
    case Nv30ExternalKind::W83l785ts: {
      uint8_t lo = 0, hi = 0, chip = 0, config = 0, r52 = 0;
      if (!rd_at(address7, 0x4c, &lo) || !rd_at(address7, 0x4d, &hi) || !rd_at(address7, 0x4e, &chip) || !rd_at(address7, 0x40, &config) ||
          !rd_at(address7, 0x52, &r52)) {
        return false;
      }
      if (((uint32_t{hi} << 8) | lo) != 0x5ca3 || chip != 0x70) return false;
      if ((config & 0x80) != 0 || (r52 & 0xfc) != 0) return false;
      break;
    }
    case Nv30ExternalKind::W83781d: {
      uint8_t bank = 0, vendor = 0, chip = 0;
      if (!rd_at(address7, 0x4e, &bank) || !rd_at(address7, 0x4f, &vendor) || !rd_at(address7, 0x58, &chip)) return false;
      // 0x4e bit 7 selects which vendor byte 0x4f shows: the high one (0x5c Winbond, 0x12 Asus) or the low one (0xa3, 0xc3).
      const bool high = (bank & 0x80) != 0;
      const bool vendor_ok = high ? (vendor == 0x5c || vendor == 0x12) : (vendor == 0xa3 || vendor == 0xc3);
      if (!vendor_ok || (chip != 0x10 && chip != 0x11)) return false;
      break;
    }
    case Nv30ExternalKind::F75375: {
      uint8_t v_hi = 0, v_lo = 0, c_hi = 0, c_lo = 0;
      if (!rd_at(address7, 0x5d, &v_hi) || !rd_at(address7, 0x5e, &v_lo) || !rd_at(address7, 0x5a, &c_hi) || !rd_at(address7, 0x5b, &c_lo)) {
        return false;
      }
      const uint32_t vendor = (uint32_t{v_hi} << 8) | v_lo, chip = (uint32_t{c_hi} << 8) | c_lo;
      if (vendor != 0x1934 || (chip != 0x0306 && chip != 0x0204 && chip != 0x0410)) return false;
      d.f75387 = chip == 0x0410;
      break;
    }
    case Nv30ExternalKind::None:
      return false;
  }
  *out = d;
  return true;
}

Nv30Status Nv30ExternalSensor::probe(const nv_vbios::NvVbiosExtdevEntry* extdev, bool no_probe) {
  device_ = Nv30ExternalDevice{};
  // Step 1: the DCB external-device entry (its address is the 8-bit form).
  if (extdev != nullptr && (extdev->type == nv_vbios::kExtdevLm89 || extdev->type == nv_vbios::kExtdevAdt7473)) {
    const bool adt = extdev->type == nv_vbios::kExtdevAdt7473;
    const Nv30ExternalKind kind = adt ? Nv30ExternalKind::Adt7473 : Nv30ExternalKind::Lm90;
    Nv30ExternalDevice d;
    if (identify(kind, static_cast<uint8_t>(extdev->address8 >> 1), adt ? kNv30ExtdevAdt7473HalfPeriodUs : 0, &d)) {
      d.from_extdev = true;
      device_ = d;
      return Nv30Status::Ok;
    }
    bus_.set_half_period_us(0);
    return Nv30Status::Unsupported;
  }
  // Step 2: the fixed list, unless the table says not to probe.
  if (!no_probe) {
    for (const Nv30ExternalProbe& p : kNv30ExternalProbes) {
      Nv30ExternalDevice d;
      if (identify(p.kind, p.address7, p.half_period_us, &d)) {
        device_ = d;
        return Nv30Status::Ok;
      }
    }
  }
  bus_.set_half_period_us(0);
  return Nv30Status::Unsupported;
}

Nv30Status Nv30ExternalSensor::read_lm90_remote(int32_t* millicelsius) {
  // High, low, high again; a changed high byte means a conversion landed between the reads: read the low byte again.
  uint8_t high = 0, low = 0, again = 0;
  if (!rd(0x01, &high) || !rd(0x10, &low) || !rd(0x01, &again)) [[unlikely]] {
    return Nv30Status::Timeout;
  }
  if (again != high) {
    high = again;
    if (!rd(0x10, &low)) [[unlikely]] {
      return Nv30Status::Timeout;
    }
  }
  const uint32_t word = (uint32_t{high} << 8) | (low & 0xe0u);   // the low byte holds 3 significant bits
  int32_t v256 = 0;                                              // 1/256 degree
  if (device_.extended_range) v256 = static_cast<int32_t>(word) - 0x4000;   // offset-64 format
  else v256 = static_cast<int16_t>(static_cast<uint16_t>(word));
  if (device_.add_16) v256 += 16 * 256;
  *millicelsius = static_cast<int32_t>((int64_t{v256} * 1000) / 256);
  return Nv30Status::Ok;
}

Nv30Status Nv30ExternalSensor::read_millicelsius(int32_t offset_constant_c, int32_t* millicelsius) {
  int32_t m = 0;
  switch (device_.kind) {
    case Nv30ExternalKind::None:
      return Nv30Status::Unsupported;
    case Nv30ExternalKind::Lm99:
    case Nv30ExternalKind::Lm90:
    case Nv30ExternalKind::Adm1021:
    case Nv30ExternalKind::Lm63: {
      const Nv30Status s = read_lm90_remote(&m);
      if (s != Nv30Status::Ok) [[unlikely]] {
        return s;
      }
      break;
    }
    case Nv30ExternalKind::Adt7473: {
      uint8_t high = 0, ext = 0;
      if (!rd(0x25, &high) || !rd(0x77, &ext)) [[unlikely]] {
        return Nv30Status::Timeout;
      }
      const int32_t ten = static_cast<int32_t>((uint32_t{high} << 2) | ((ext >> 2) & 3u));   // remote 1: EXTEND2 bits 3:2
      // Two's complement: signed 10 bits; otherwise offset-64 (subtract 256 quarter-degrees).
      const int32_t quarters = device_.adt7473_twos_complement ? (ten >= 512 ? ten - 1024 : ten) : ten - 256;
      m = quarters * 250;
      break;
    }
    case Nv30ExternalKind::W83l785ts: {
      // Linux retries failed reads of this part (reported unreliable on some boards); three tries is this unit's choice.
      uint8_t t = 0;
      bool ok = false;
      for (uint32_t tries = 0; tries < 3 && !ok; ++tries) ok = rd(0x27, &t);
      if (!ok) [[unlikely]] {
        return Nv30Status::Timeout;
      }
      m = int32_t{static_cast<int8_t>(t)} * 1000;
      break;
    }
    case Nv30ExternalKind::W83781d: {
      uint8_t t = 0;
      if (!rd(0x27, &t)) [[unlikely]] {
        return Nv30Status::Timeout;
      }
      m = int32_t{static_cast<int8_t>(t)} * 1000;
      break;
    }
    case Nv30ExternalKind::F75375: {
      // Temperature 1 (0x14) is taken as the GPU diode (see the status file); F75387 adds a low byte (0x1a) in 1/256 degree.
      uint8_t t = 0, low = 0;
      if (!rd(0x14, &t)) [[unlikely]] {
        return Nv30Status::Timeout;
      }
      if (device_.f75387 && !rd(0x1a, &low)) [[unlikely]] {
        return Nv30Status::Timeout;
      }
      m = static_cast<int32_t>((int64_t{t} * 256 + low) * 1000 / 256);
      break;
    }
  }
  *millicelsius = m + offset_constant_c * 1000;
  return Nv30Status::Ok;
}

Nv30Status Nv30ExternalSensor::read_fan_rpm(uint32_t* rpm) {
  uint8_t lo = 0, hi = 0;
  uint32_t count = 0;
  if (device_.kind == Nv30ExternalKind::Adt7473) {
    if (!rd(0x28, &lo) || !rd(0x29, &hi)) [[unlikely]] {   // low byte first
      return Nv30Status::Timeout;
    }
    count = (uint32_t{hi} << 8) | lo;
  } else if (device_.kind == Nv30ExternalKind::Lm63) {
    if (!rd(0x46, &lo) || !rd(0x47, &hi)) [[unlikely]] {
      return Nv30Status::Timeout;
    }
    count = ((uint32_t{hi} << 8) | lo) & ~3u;   // the low two bits are masked
  } else {
    return Nv30Status::Unsupported;
  }
  *rpm = (count == 0 || count == 0xffff || (device_.kind == Nv30ExternalKind::Lm63 && count == 0xfffc)) ? 0 : 5'400'000u / count;
  return Nv30Status::Ok;
}

Nv30Status Nv30ExternalSensor::set_adt7473_pwm(bool manual, uint32_t percent) {
  if (device_.kind != Nv30ExternalKind::Adt7473) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (percent > 100) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  uint8_t config = 0;
  if (!rd(0x5c, &config)) [[unlikely]] {
    return Nv30Status::Timeout;
  }
  const uint8_t source = manual ? 7 : 0;   // 7 manual, 0 remote 1 (the GPU diode)
  const uint8_t next = static_cast<uint8_t>((config & 0x1f) | (source << 5));
  if (bus_.write_byte(device_.address7, 0x5c, next) != NvVbiosI2cStatus::Ok) [[unlikely]] {
    return Nv30Status::Timeout;
  }
  if (!manual) return Nv30Status::Ok;
  const uint8_t duty = static_cast<uint8_t>((percent * 255 + 50) / 100);
  if (bus_.write_byte(device_.address7, 0x30, duty) != NvVbiosI2cStatus::Ok) [[unlikely]] {
    return Nv30Status::Timeout;
  }
  return Nv30Status::Ok;
}

}  // namespace hardware::nv_nv30
