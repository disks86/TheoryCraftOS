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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTableReader.hpp"

namespace hardware {
namespace nv_vbios {

// --- Voltage table -----------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_voltage_table(const NvVbiosRom& rom, uint32_t table, NvVbiosVoltageTable* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosVoltageTable v;
  v.table = table;
  if (!t.u8(0, &v.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  bool ok = true;
  switch (v.version) {
    case 0x12:
      v.header_length = 5;
      ok = t.u8(2, &v.entry_count) && t.u8(1, &v.entry_length) && t.u8(4, &v.vid_mask);
      break;
    case 0x20:
      ok = t.u8(1, &v.header_length) && t.u8(2, &v.entry_count) && t.u8(3, &v.entry_length) && t.u8(5, &v.vid_mask);
      break;
    case 0x30:
      ok = t.u8(1, &v.header_length) && t.u8(3, &v.entry_count) && t.u8(2, &v.entry_length) && t.u8(4, &v.vid_mask);
      break;
    case 0x40: {
      uint32_t base = 0, max = 0;
      int16_t step = 0;
      ok = t.u8(1, &v.header_length) && t.u8(3, &v.entry_count) && t.u8(2, &v.entry_length) && t.u32(4, &base) && t.s16(8, &step) &&
           t.u8(0x0b, &v.vid_mask);
      if (!ok) break;
      if (v.header_length >= 0x12 && !t.u32(0x0e, &max)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      if (base > INT32_MAX) [[unlikely]] return NvVbiosTableStatus::Invalid;
      v.ranged = true;
      v.base_uv = static_cast<int32_t>(base);
      v.step_uv = step;
      const int64_t top = int64_t{v.base_uv} + int64_t{v.step_uv} * v.vid_mask;
      const int64_t low = top < v.base_uv ? top : v.base_uv, high = top < v.base_uv ? v.base_uv : top;
      if (low < 0) [[unlikely]] return NvVbiosTableStatus::Invalid;
      v.min_uv = static_cast<uint32_t>(low);
      v.max_uv = max != 0 ? max : static_cast<uint32_t>(high);
      break;
    }
    case 0x50: {
      uint8_t flags = 0;
      uint32_t base = 0;
      ok = t.u8(1, &v.header_length) && t.u8(3, &v.entry_count) && t.u8(2, &v.entry_length) && t.u8(4, &flags) && t.u32(0x0a, &v.min_uv) &&
           t.u32(0x0e, &v.max_uv) && t.u32(0x12, &base);
      if (!ok) break;
      v.base_uv = static_cast<int32_t>(base & 0x00ffffff);
      v.pwm = (flags & 1) != 0;
      if (v.pwm) {
        if (v.header_length < 0x1a) [[unlikely]] return NvVbiosTableStatus::Invalid;
        ok = t.u32(5, &v.pwm_hz) && t.u32(0x16, &v.range_uv);
      } else {
        ok = t.u8(6, &v.vid_mask);
        v.ranged = (flags & 2) != 0;
        if (ok && v.ranged) {
          int16_t step = 0;
          if (v.header_length < 0x18) [[unlikely]] return NvVbiosTableStatus::Invalid;
          ok = t.s16(0x16, &step);
          v.step_uv = step;
        }
      }
      break;
    }
    default:
      return NvVbiosTableStatus::UnknownVersion;
  }
  if (!ok) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (!v.ranged && !v.pwm && v.entry_count != 0 && v.entry_length < (v.version == 0x50 ? 4 : 2)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = v;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_voltage_entry(const NvVbiosRom& rom, const NvVbiosVoltageTable& v, uint32_t index, uint32_t* uv, uint8_t* vid) {
  if (v.ranged || v.pwm || index >= v.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{v.table} + v.header_length + uint64_t{index} * v.entry_length;
  if (v.version == 0x50) {
    uint32_t word = 0;
    if (!rom.rd32(at, &word)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    *uv = word & 0x001fffff;
    *vid = static_cast<uint8_t>((word >> 23) & 0xff);
    return NvVbiosTableStatus::Ok;
  }
  uint8_t volt = 0, id = 0;
  if (!rom.rd8(at, &volt) || !rom.rd8(at + 1, &id)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  *uv = uint32_t{volt} * 10000;
  *vid = v.version == 0x30 ? static_cast<uint8_t>(id >> 2) : id;
  return NvVbiosTableStatus::Ok;
}

uint8_t usable_vid_mask(uint8_t vid_mask, const bool (&gpio_present)[8]) {
  uint8_t mask = 0;
  for (uint32_t i = 0; i < 8; ++i) mask |= static_cast<uint8_t>(uint32_t{gpio_present[i]} << i);
  return vid_mask & mask;
}

NvVbiosTableStatus choose_vid(const NvVbiosRom& rom, const NvVbiosVoltageTable& v, uint8_t usable_mask, uint32_t request_uv, uint8_t* vid, uint32_t* uv) {
  bool found = false;
  uint32_t best_uv = 0;
  uint8_t best_vid = 0;
  const auto consider = [&](uint8_t id, uint32_t volts) {
    if ((id & ~usable_mask) != 0 || volts < request_uv) return;
    if (!found || volts < best_uv) {
      found = true;
      best_uv = volts;
      best_vid = id;
    }
  };
  if (v.pwm) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (v.ranged) {
    for (uint32_t id = 0; id <= 0xff; ++id) {
      if ((id & ~uint32_t{v.vid_mask}) != 0) continue;
      const int64_t volts = int64_t{v.base_uv} + int64_t{v.step_uv} * id;
      if (volts < 0 || volts > UINT32_MAX) continue;
      consider(static_cast<uint8_t>(id), static_cast<uint32_t>(volts));
    }
  } else {
    for (uint32_t i = 0; i < v.entry_count; ++i) {
      uint32_t volts = 0;
      uint8_t id = 0;
      const NvVbiosTableStatus status = read_voltage_entry(rom, v, i, &volts, &id);
      if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
      consider(id, volts);
    }
  }
  if (!found) return NvVbiosTableStatus::Absent;
  *vid = best_vid;
  *uv = best_uv;
  return NvVbiosTableStatus::Ok;
}

bool voltage_uses_pwm(const NvVbiosVoltageTable& table, bool pwm_gpio_present) {
  return table.version == 0x50 && table.pwm && pwm_gpio_present;
}

bool pwm_period(uint32_t pwm_hz, uint32_t* period) {
  if (pwm_hz == 0 || pwm_hz > kPwmClockHz) [[unlikely]] return false;
  *period = kPwmClockHz / pwm_hz;
  return true;
}

bool pwm_duty(const NvVbiosVoltageTable& v, uint32_t period, uint32_t uv, uint32_t* duty) {
  if (v.range_uv == 0 || period == 0) [[unlikely]] return false;
  if (int64_t{uv} <= v.base_uv) {
    *duty = 0;
    return true;
  }
  const uint64_t above = static_cast<uint64_t>(int64_t{uv} - v.base_uv);
  const uint64_t value = (above * period + v.range_uv - 1) / v.range_uv;   // ceil; at most 2^32 x 2^32 / 1
  *duty = value > period ? period : static_cast<uint32_t>(value);
  return true;
}

bool pwm_set_voltage(driver::IRegisterSpace& registers, const NvVbiosVoltageTable& v, uint32_t uv) {
  uint32_t period = 0, duty = 0;
  if (!pwm_period(v.pwm_hz, &period) || !pwm_duty(v, period, uv, &duty)) [[unlikely]] return false;
  registers.write32(kPwmPeriodRegister, period);
  registers.write32(kPwmDutyRegister, kPwmLatch | duty);
  return true;
}

bool pwm_get_voltage(driver::IRegisterSpace& registers, const NvVbiosVoltageTable& v, uint32_t* uv) {
  const uint32_t period = registers.read32(kPwmPeriodRegister);
  const uint32_t duty = registers.read32(kPwmDutyRegister) & ~kPwmLatch;
  if (period == 0 || period == 0xffffffff) [[unlikely]] return false;   // unprogrammed, or a device that reads all-ones
  const int64_t volts = int64_t{v.base_uv} + static_cast<int64_t>(uint64_t{v.range_uv} * duty / period);
  if (volts < 0 || volts > UINT32_MAX) [[unlikely]] return false;
  *uv = static_cast<uint32_t>(volts);
  return true;
}

// --- Voltage map -------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_vmap_table(const NvVbiosRom& rom, uint32_t table, NvVbiosVmapTable* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosVmapTable m;
  m.table = table;
  if (!t.u8(0, &m.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (m.version != 0x10 && m.version != 0x20) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &m.header_length) || !t.u8(3, &m.entry_count) || !t.u8(2, &m.entry_length)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (m.version == 0x20) {
    if (!t.u8(7, &m.max_id[0]) || !t.u8(8, &m.max_id[1])) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (m.header_length >= 0x0d && !t.u8(0x0c, &m.max_id[2])) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  if (m.entry_count != 0 && m.entry_length < (m.version == 0x10 ? 0x14 : 0x22)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = m;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_vmap_entry(const NvVbiosRom& rom, const NvVbiosVmapTable& m, uint32_t id, NvVbiosVmapEntry* out) {
  if (id >= m.entry_count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  EntryReader e(rom, uint64_t{m.table} + m.header_length + uint64_t{id} * m.entry_length, m.entry_length);
  NvVbiosVmapEntry entry;
  bool ok = true;
  if (m.version == 0x10) {
    ok = e.u32(0x00, &entry.min_uv) && e.u32(0x04, &entry.max_uv);
    for (uint32_t i = 0; ok && i < 3; ++i) ok = e.s32(0x08 + 4 * i, &entry.arg[i]);
  } else {
    ok = e.u8(0x00, &entry.mode) && e.u8(0x01, &entry.link) && e.u32(0x02, &entry.min_uv) && e.u32(0x06, &entry.max_uv);
    for (uint32_t i = 0; ok && i < 6; ++i) ok = e.s32(0x0a + 4 * i, &entry.arg[i]);
  }
  if (!ok) [[unlikely]] return e.status();
  *out = entry;
  return NvVbiosTableStatus::Ok;
}

namespace {

// a x b x c x 15625 >> shift, with overflow reported.
bool fixed_term(int64_t a, int64_t b, int64_t c, uint32_t shift, int64_t* out) {
  int64_t value = 0;
  if (__builtin_mul_overflow(a, b, &value) || __builtin_mul_overflow(value, c, &value) || __builtin_mul_overflow(value, int64_t{15625}, &value))
      [[unlikely]]
    return false;
  *out = value >> shift;   // arithmetic shift (C++20)
  return true;
}

bool accumulate(int64_t* sum, int64_t term) { return !__builtin_add_overflow(*sum, term, sum); }

// One entry's clamped value.
bool vmap_entry_value(const NvVbiosVmapTable& m, const NvVbiosVmapEntry& e, int64_t s, int64_t t, int64_t* out) {
  int64_t uv = 0;
  const uint8_t mode = m.version == 0x10 ? 0 : e.mode;
  switch (mode) {
    case 0: {
      int64_t ss = 0, term = 0;
      if (__builtin_mul_overflow(s, s, &ss)) [[unlikely]] return false;
      uv = e.arg[0] / 10;
      if (__builtin_mul_overflow(int64_t{e.arg[1]}, s, &term) || !accumulate(&uv, term / 10)) [[unlikely]] return false;
      if (__builtin_mul_overflow(int64_t{e.arg[2]}, ss, &term) || !accumulate(&uv, term / 100000)) [[unlikely]] return false;
      break;
    }
    case 1: {
      int64_t term = 0;
      const struct { int32_t arg; int64_t b, c; uint32_t shift; } terms[6] = {
          {e.arg[0], 1, 1, 18}, {e.arg[1], s, 1, 18}, {e.arg[2], t, 1, 10}, {e.arg[3], s, t, 18}, {e.arg[4], s, s, 30}, {e.arg[5], t, t, 18}};
      for (const auto& x : terms)
        if (!fixed_term(x.arg, x.b, x.c, x.shift, &term) || !accumulate(&uv, term)) [[unlikely]] return false;
      break;
    }
    case 3:
      uv = (int64_t{e.min_uv} + e.max_uv) / 2;
      break;
    default:   // mode 2 and modes the document does not name
      uv = e.min_uv;
      break;
  }
  uv = uv < int64_t{e.min_uv} ? int64_t{e.min_uv} : uv;
  uv = uv > int64_t{e.max_uv} ? int64_t{e.max_uv} : uv;
  *out = uv;
  return true;
}

// Walks `id` and its links, adding each entry's value (or minimum).
NvVbiosTableStatus vmap_walk(const NvVbiosRom& rom, const NvVbiosVmapTable* m, uint32_t id, int32_t speedo, int32_t celsius, bool minimum,
                             uint32_t* uv) {
  if (!m) {
    *uv = id * 10000;
    return NvVbiosTableStatus::Ok;
  }
  int64_t total = 0;
  for (uint32_t steps = 0;; ++steps) {
    if (steps > m->entry_count) [[unlikely]] return NvVbiosTableStatus::Invalid;   // a loop of links
    NvVbiosVmapEntry e;
    const NvVbiosTableStatus status = read_vmap_entry(rom, *m, id, &e);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    int64_t value = e.min_uv;
    if (!minimum && !vmap_entry_value(*m, e, speedo, celsius, &value)) [[unlikely]] return NvVbiosTableStatus::Invalid;
    total += value;
    if (m->version == 0x10 || e.link == 0xff) break;
    id = e.link;
  }
  if (total < 0 || total > UINT32_MAX) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *uv = static_cast<uint32_t>(total);
  return NvVbiosTableStatus::Ok;
}

}  // namespace

NvVbiosTableStatus vmap_voltage(const NvVbiosRom& rom, const NvVbiosVmapTable* m, uint32_t id, int32_t speedo, int32_t celsius, uint32_t* uv) {
  return vmap_walk(rom, m, id, speedo, celsius, false, uv);
}

NvVbiosTableStatus vmap_min_voltage(const NvVbiosRom& rom, const NvVbiosVmapTable* m, uint32_t id, uint32_t* uv) {
  return vmap_walk(rom, m, id, 0, 0, true, uv);
}

// --- Thermal -----------------------------------------------------------------------------------------------------------------------------

namespace {

struct ThermalHeader {
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0;
};

NvVbiosTableStatus thermal_header(const NvVbiosRom& rom, uint32_t table, ThermalHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  if (!t.u8(0, &out->version) || !t.u8(1, &out->header_length) || !t.u8(2, &out->entry_length) || !t.u8(3, &out->entry_count)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (out->entry_count != 0 && out->entry_length < 3) [[unlikely]] return NvVbiosTableStatus::Invalid;
  return NvVbiosTableStatus::Ok;
}

bool thermal_item(const NvVbiosRom& rom, uint32_t table, const ThermalHeader& h, uint32_t index, uint8_t* id, uint16_t* value) {
  const uint64_t at = uint64_t{table} + h.header_length + uint64_t{index} * h.entry_length;
  return rom.rd8(at, id) && rom.rd16(at + 1, value);
}

NvVbiosThreshold threshold_of(uint16_t value) {
  return NvVbiosThreshold{static_cast<int32_t>((value >> 4) & 0xff), static_cast<uint8_t>(value & 0x0f), true};
}

void raise_hysteresis(uint8_t* hysteresis) {
  if (*hysteresis < 2) *hysteresis = 2;
}

uint8_t clamp_duty(uint32_t duty) { return static_cast<uint8_t>(duty > 100 ? 100 : duty); }

constexpr uint8_t kTripDuty[16] = {0, 0, 25, 0, 40, 0, 50, 0, 75, 0, 85, 0, 100, 0, 100, 0};

}  // namespace

NvVbiosTableStatus parse_thermal_sensor(const NvVbiosRom& rom, uint32_t table, NvVbiosThermalSensor* out) {
  ThermalHeader h;
  const NvVbiosTableStatus status = thermal_header(rom, table, &h);
  if (status != NvVbiosTableStatus::Ok) return status;
  NvVbiosThermalSensor s;
  int32_t sensor_section = -1;
  for (uint32_t i = 0; i < h.entry_count; ++i) {
    uint8_t id = 0;
    uint16_t value = 0;
    if (!thermal_item(rom, table, h, i, &id, &value)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    const int16_t signed_value = static_cast<int16_t>(value);
    switch (id) {
      case 0x00:
        if (value != 0) goto done;   // an ambient (board) section: the core sensor's part has ended
        break;
      case 0x01:
        ++sensor_section;
        if (sensor_section == 0) s.offset_constant = static_cast<int8_t>(value >> 8) / 2;
        break;
      case 0x04: s.critical = threshold_of(value); break;
      case 0x07: s.down_clock = threshold_of(value); break;
      case 0x08: s.fan_boost = threshold_of(value); break;
      case 0x32: s.shutdown = threshold_of(value); break;
      case 0x10: if (sensor_section == 0) s.offset_numerator = signed_value; break;
      case 0x11: if (sensor_section == 0) s.offset_denominator = signed_value; break;
      case 0x12: if (sensor_section == 0) s.slope_multiplier = signed_value; break;
      case 0x13: if (sensor_section == 0) s.slope_divisor = signed_value; break;
      default: break;
    }
  }
done:
  raise_hysteresis(&s.critical.hysteresis);
  raise_hysteresis(&s.down_clock.hysteresis);
  raise_hysteresis(&s.fan_boost.hysteresis);
  raise_hysteresis(&s.shutdown.hysteresis);
  *out = s;
  return NvVbiosTableStatus::Ok;
}

bool sensor_temperature(const NvVbiosThermalSensor& s, int32_t raw, int32_t* celsius) {
  if (!s.calibrated()) [[unlikely]] return false;
  const int64_t t = int64_t{raw} * s.slope_multiplier / s.slope_divisor + int64_t{s.offset_numerator} / s.offset_denominator + s.offset_constant - 8;
  *celsius = t < 0 ? 0 : (t > INT32_MAX ? INT32_MAX : static_cast<int32_t>(t));
  return true;
}

NvVbiosTableStatus parse_thermal_fan(const NvVbiosRom& rom, uint32_t table, NvVbiosFanSettings* out) {
  ThermalHeader h;
  const NvVbiosTableStatus status = thermal_header(rom, table, &h);
  if (status != NvVbiosTableStatus::Ok) return status;
  NvVbiosFanSettings f;
  bool have_pwm = false, have_linear = false;
  for (uint32_t i = 0; i < h.entry_count; ++i) {
    uint8_t id = 0;
    uint16_t value = 0;
    if (!thermal_item(rom, table, h, i, &id, &value)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    switch (id) {
      case 0x22:
        f.min_duty = clamp_duty(value & 0xff);
        f.max_duty = clamp_duty(value >> 8);
        break;
      case 0x24:
        if (f.trip_count < NvVbiosFanSettings::kMaxTripPoints) {
          NvVbiosTripPoint& p = f.trip[f.trip_count++];
          p.celsius = (value >> 4) & 0xff;
          p.hysteresis = static_cast<uint8_t>(value & 0x0f);
          raise_hysteresis(&p.hysteresis);
          p.duty = kTripDuty[value >> 12];
        } else {
          f.trips_truncated = true;
        }
        break;
      case 0x25:
        if (f.trip_count != 0) f.trip[f.trip_count - 1].duty = clamp_duty(value & 0xff);
        break;
      case 0x26:
        if (!have_pwm) f.pwm_hz = value;
        have_pwm = true;
        break;
      case 0x3b: f.bump_ms = value; break;
      case 0x3c: f.slowdown_ms = value; break;
      case 0x46:
        f.linear_min_c = value & 0xff;
        f.linear_max_c = value >> 8;
        have_linear = true;
        break;
      default: break;
    }
  }
  if (f.min_duty > f.max_duty) f.min_duty = f.max_duty;
  f.mode = f.trip_count != 0 ? NvVbiosFanMode::TripPoints : (have_linear ? NvVbiosFanMode::Linear : NvVbiosFanMode::Other);
  *out = f;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus apply_fan_table(const NvVbiosRom& rom, uint32_t table, NvVbiosFanSettings* fan) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  uint8_t version = 0, header_length = 0, entry_length = 0, entry_count = 0;
  if (!t.u8(0, &version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &header_length) || !t.u8(2, &entry_length) || !t.u8(3, &entry_count)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (entry_count == 0 || entry_length < 0x0f) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint64_t at = uint64_t{table} + header_length;
  uint8_t type = 0, min = 0, max = 0;
  uint32_t hz = 0;
  if (!rom.rd8(at, &type) || !rom.rd8(at + 2, &min) || !rom.rd8(at + 3, &max) || !rom.rd32(at + 0x0b, &hz)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  fan->fan_type = type;
  fan->min_duty = clamp_duty(min);
  fan->max_duty = clamp_duty(max);
  if (fan->min_duty > fan->max_duty) fan->min_duty = fan->max_duty;
  fan->pwm_hz = hz & 0x00ffffff;
  fan->mode = NvVbiosFanMode::Linear;
  fan->from_fan_table = true;
  return NvVbiosTableStatus::Ok;
}

// --- Fan control -------------------------------------------------------------------------------------------------------------------------

bool fan_gpio_usable(uint8_t line, uint8_t log_on) { return !(line != 16 && (log_on & 2) != 0); }

uint8_t fan_duty_trip_points(const NvVbiosFanSettings& fan, int32_t celsius, int32_t* last) {
  int32_t chosen = -1;
  for (uint32_t i = 0; i < fan.trip_count; ++i)
    if (fan.trip[i].celsius <= celsius) chosen = static_cast<int32_t>(i);
  if (*last >= 0 && *last < fan.trip_count) {
    const NvVbiosTripPoint& p = fan.trip[*last];
    if (p.celsius - p.hysteresis < celsius && celsius <= p.celsius) chosen = *last;
  }
  *last = chosen;
  return chosen >= 0 ? fan.trip[chosen].duty : 0;
}

uint8_t fan_duty_linear(uint8_t min_duty, uint8_t max_duty, int32_t min_c, int32_t max_c, int32_t celsius) {
  if (celsius <= min_c) return min_duty;
  if (celsius >= max_c) return max_duty;
  const int64_t duty = int64_t{min_duty} + (int64_t{celsius} - min_c) * (int64_t{max_duty} - min_duty) / (int64_t{max_c} - min_c);
  return static_cast<uint8_t>(duty);
}

uint8_t fan_target_duty(const NvVbiosFanSettings& fan, const NvVbiosThermalSensor& sensor, int32_t celsius, int32_t perf_duty, int32_t* last_trip) {
  switch (fan.mode) {
    case NvVbiosFanMode::TripPoints: return fan_duty_trip_points(fan, celsius, last_trip);
    case NvVbiosFanMode::Linear: return fan_duty_linear(fan.min_duty, fan.max_duty, fan.linear_min_c, fan.linear_max_c, celsius);
    case NvVbiosFanMode::Other: break;
  }
  if (perf_duty >= 0) return clamp_duty(static_cast<uint32_t>(perf_duty));
  return fan_duty_linear(fan.min_duty, fan.max_duty, 30, sensor.fan_boost.celsius, celsius);
}

uint8_t fan_step(const NvVbiosFanSettings& fan, uint8_t current, uint8_t target, uint32_t* wait_ms) {
  constexpr uint8_t kMaxStep = 3;
  if (target > current) {
    *wait_ms = fan.bump_ms;
    return target - current > kMaxStep ? static_cast<uint8_t>(current + kMaxStep) : target;
  }
  if (target < current) {
    *wait_ms = fan.slowdown_ms;
    return current - target > kMaxStep ? static_cast<uint8_t>(current - kMaxStep) : target;
  }
  *wait_ms = 0;
  return current;
}

bool fan_pwm_duty(uint32_t period, uint32_t percent, bool inverted, uint32_t* duty) {
  if (period == 0 || percent > 100) [[unlikely]] return false;
  const uint32_t value = static_cast<uint32_t>((uint64_t{period} * percent + 99) / 100);
  *duty = inverted ? period - value : value;
  return true;
}

bool fan_pwm_percent(uint32_t period, uint32_t duty, bool inverted, uint32_t* percent) {
  if (period == 0 || duty > period) [[unlikely]] return false;
  const uint32_t value = inverted ? period - duty : duty;
  *percent = static_cast<uint32_t>(uint64_t{value} * 100 / period);
  return true;
}

}  // namespace nv_vbios
}  // namespace hardware
