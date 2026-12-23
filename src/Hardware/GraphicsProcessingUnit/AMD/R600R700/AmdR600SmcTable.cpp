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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600SmcTable.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_r600 {

namespace {

constexpr uint32_t kMclkUnionBytes = 36;   // the RV770 form, the larger

void put_voltage(ByteWriter& w, const AmdR600SmcVoltage& v) {
  w.be16(v.value);
  w.u8(v.index);
  w.u8(0);
}

AmdR600SmcVoltage get_voltage(ByteReader& r) {
  AmdR600SmcVoltage v;
  v.value = r.be16();
  v.index = r.u8();
  (void)r.u8();
  return v;
}

void put_level(ByteWriter& w, const AmdR600SmcLevel& l, AmdR600SmcMclkForm form) {
  w.u8(l.arb_value);
  w.u8(l.seq_value);
  w.u8(l.display_watermark);
  w.u8(l.gen2_pcie);
  w.u8(l.gen2_xsp);
  w.u8(l.backbias);
  w.u8(l.strobe_mode);
  w.u8(l.mc_flags);
  w.be32(l.a_t);
  w.be32(l.b_sp);
  w.be32(l.sclk.spll_func_cntl);
  w.be32(l.sclk.spll_func_cntl_2);
  w.be32(l.sclk.spll_func_cntl_3);
  w.be32(l.sclk.spll_spread_spectrum);
  w.be32(l.sclk.spll_spread_spectrum_2);
  w.be32(l.sclk.sclk_value);
  const uint64_t mclk_start = w.position();
  if (form == AmdR600SmcMclkForm::Rv770) {
    const AmdR600SmcMclk770& m = l.mclk770;
    w.be32(m.mpll_ad_func_cntl);
    w.be32(m.mpll_ad_func_cntl_2);
    w.be32(m.mpll_dq_func_cntl);
    w.be32(m.mpll_dq_func_cntl_2);
    w.be32(m.mclk_pwrmgt_cntl);
    w.be32(m.dll_cntl);
    w.be32(m.mpll_ss);
    w.be32(m.mpll_ss2);
    w.be32(m.mclk_value);
  } else {
    const AmdR600SmcMclk730& m = l.mclk730;
    w.be32(m.mclk_pwrmgt_cntl);
    w.be32(m.dll_cntl);
    w.be32(m.mpll_func_cntl);
    w.be32(m.mpll_func_cntl_2);
    w.be32(m.mpll_func_cntl_3);
    w.be32(m.mpll_ss);
    w.be32(m.mpll_ss2);
    w.be32(m.mclk_value);
  }
  w.zeros(kMclkUnionBytes - (w.position() - mclk_start));
  put_voltage(w, l.vddc);
  put_voltage(w, l.mvdd);
  put_voltage(w, l.vddci);
  w.zeros(2);   // reserved
  w.u8(l.state_flags);
  w.u8(0);
}

AmdR600SmcLevel get_level(ByteReader& r, AmdR600SmcMclkForm form) {
  AmdR600SmcLevel l;
  l.arb_value = r.u8();
  l.seq_value = r.u8();
  l.display_watermark = r.u8();
  l.gen2_pcie = r.u8();
  l.gen2_xsp = r.u8();
  l.backbias = r.u8();
  l.strobe_mode = r.u8();
  l.mc_flags = r.u8();
  l.a_t = r.be32();
  l.b_sp = r.be32();
  l.sclk.spll_func_cntl = r.be32();
  l.sclk.spll_func_cntl_2 = r.be32();
  l.sclk.spll_func_cntl_3 = r.be32();
  l.sclk.spll_spread_spectrum = r.be32();
  l.sclk.spll_spread_spectrum_2 = r.be32();
  l.sclk.sclk_value = r.be32();
  const uint64_t mclk_start = r.position();
  if (form == AmdR600SmcMclkForm::Rv770) {
    AmdR600SmcMclk770& m = l.mclk770;
    m.mpll_ad_func_cntl = r.be32();
    m.mpll_ad_func_cntl_2 = r.be32();
    m.mpll_dq_func_cntl = r.be32();
    m.mpll_dq_func_cntl_2 = r.be32();
    m.mclk_pwrmgt_cntl = r.be32();
    m.dll_cntl = r.be32();
    m.mpll_ss = r.be32();
    m.mpll_ss2 = r.be32();
    m.mclk_value = r.be32();
  } else {
    AmdR600SmcMclk730& m = l.mclk730;
    m.mclk_pwrmgt_cntl = r.be32();
    m.dll_cntl = r.be32();
    m.mpll_func_cntl = r.be32();
    m.mpll_func_cntl_2 = r.be32();
    m.mpll_func_cntl_3 = r.be32();
    m.mpll_ss = r.be32();
    m.mpll_ss2 = r.be32();
    m.mclk_value = r.be32();
  }
  (void)r.skip(kMclkUnionBytes - (r.position() - mclk_start));
  l.vddc = get_voltage(r);
  l.mvdd = get_voltage(r);
  l.vddci = get_voltage(r);
  (void)r.skip(2);
  l.state_flags = r.u8();
  (void)r.skip(1);
  return l;
}

void put_state(ByteWriter& w, const AmdR600SmcSwState& s, AmdR600SmcMclkForm form) {
  w.u8(s.flags);
  w.zeros(3);
  for (const AmdR600SmcLevel& level : s.levels) put_level(w, level, form);
}

void get_state(ByteReader& r, AmdR600SmcMclkForm form, AmdR600SmcSwState* s) {
  s->flags = r.u8();
  (void)r.skip(3);
  for (AmdR600SmcLevel& level : s->levels) level = get_level(r, form);
}

}  // namespace

bool smc_mclk_form(const AmdR600Chip& chip, AmdR600SmcMclkForm* out) {
  if (!chip.r7xx()) [[unlikely]] return false;
  *out = chip.is(Family::RV730) || chip.is(Family::RV710) ? AmdR600SmcMclkForm::Rv730 : AmdR600SmcMclkForm::Rv770;
  return true;
}

bool encode_sw_state(const AmdR600SmcSwState& state, AmdR600SmcMclkForm form, ByteView out) {
  if (out.size() < kSmcSwStateBytes) [[unlikely]] return false;
  ByteWriter w(out.first(kSmcSwStateBytes));
  put_state(w, state, form);
  return w.ok() && w.position() == kSmcSwStateBytes;
}

bool encode_state_table(const AmdR600SmcStateTable& t, AmdR600SmcMclkForm form, ByteView out) {
  if (out.size() < kSmcStateTableBytes) [[unlikely]] return false;
  ByteWriter w(out.first(kSmcStateTableBytes));
  w.u8(t.thermal_protect_type);
  w.u8(t.system_flags);
  w.u8(t.max_vddc_index);
  w.u8(t.extra_flags);
  for (uint8_t v : t.high_smio) w.u8(v);
  for (uint32_t v : t.low_smio) w.be32(v);
  for (uint8_t v : t.high_mask) w.u8(v);
  for (uint32_t v : t.low_mask) w.be32(v);
  for (const AmdR600SmcSwState& s : t.states) put_state(w, s, form);
  return w.ok() && w.position() == kSmcStateTableBytes;
}

bool decode_sw_state(ConstByteView in, AmdR600SmcMclkForm form, AmdR600SmcSwState* out) {
  if (in.size() < kSmcSwStateBytes) [[unlikely]] return false;
  ByteReader r(in.first(kSmcSwStateBytes));
  get_state(r, form, out);
  return r.ok() && r.at_end();
}

bool decode_state_table(ConstByteView in, AmdR600SmcMclkForm form, AmdR600SmcStateTable* t) {
  if (in.size() < kSmcStateTableBytes) [[unlikely]] return false;
  ByteReader r(in.first(kSmcStateTableBytes));
  t->thermal_protect_type = r.u8();
  t->system_flags = r.u8();
  t->max_vddc_index = r.u8();
  t->extra_flags = r.u8();
  for (uint8_t& v : t->high_smio) v = r.u8();
  for (uint32_t& v : t->low_smio) v = r.be32();
  for (uint8_t& v : t->high_mask) v = r.u8();
  for (uint32_t& v : t->low_mask) v = r.be32();
  for (AmdR600SmcSwState& s : t->states) get_state(r, form, &s);
  return r.ok() && r.at_end();
}

AmdR600SmcResponseTimes smc_response_times(uint32_t xclk, uint32_t voltage_response_us, uint32_t backbias_response_us) {
  // 64-bit products: 100000 us x a 10 kHz reference of up to 0xFFFFFFFF does not fit 32 bits; the counts are clamped to a word.
  auto count = [xclk](uint32_t us) {
    const uint64_t value = uint64_t{us} * xclk / 1600;
    return value > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(value);
  };
  AmdR600SmcResponseTimes t;
  t.voltage_delay = count(voltage_response_us);
  t.backbias_delay = count(backbias_response_us);
  t.acpi_delay = count(kAcpiResponseUs);
  t.mclk_change_timeout = count(kMclkChangeTimeoutUs);
  return t;
}

AmdR600SmcStatus AmdR600SmcTables::upload(const AmdR600SmcStateTable& table) {
  if (!present_) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  const AmdR600SmcMclkForm form = form_;
  uint8_t bytes[kSmcStateTableBytes];
  if (!encode_state_table(table, form, ByteView(bytes, sizeof(bytes)))) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  return smc_.write_ram(kSmcStateTable, ConstByteView(bytes, sizeof(bytes)), kSmcRamEnd);
}

AmdR600SmcStatus AmdR600SmcTables::upload_state(AmdR600SmcSlot slot, const AmdR600SmcSwState& state) {
  if (!present_) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  const AmdR600SmcMclkForm form = form_;
  if (static_cast<uint32_t>(slot) > static_cast<uint32_t>(AmdR600SmcSlot::Ulv)) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  uint8_t bytes[kSmcSwStateBytes];
  if (!encode_sw_state(state, form, ByteView(bytes, sizeof(bytes)))) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  return smc_.write_ram(smc_slot_address(slot), ConstByteView(bytes, sizeof(bytes)), kSmcRamEnd);
}

AmdR600SmcStatus AmdR600SmcTables::read_back(AmdR600SmcStateTable* out) {
  if (!present_) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  const AmdR600SmcMclkForm form = form_;
  uint8_t bytes[kSmcStateTableBytes];
  const AmdR600SmcStatus status = smc_.read_ram(kSmcStateTable, ArrayView<uint8_t>(bytes, sizeof(bytes)), kSmcRamEnd);
  if (status != AmdR600SmcStatus::Ok) [[unlikely]] return status;
  return decode_state_table(ConstByteView(bytes, sizeof(bytes)), form, out) ? AmdR600SmcStatus::Ok : AmdR600SmcStatus::BadAddress;
}

AmdR600SmcStatus AmdR600SmcTables::write_soft(uint32_t offset, uint32_t value) {
  if (!present_) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  if ((offset & 3) != 0) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  if (offset > kSmcRamEnd - kSmcSoftRegisters - 4) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  const uint8_t bytes[4] = {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8),
                            static_cast<uint8_t>(value)};
  return smc_.write_ram(kSmcSoftRegisters + offset, ConstByteView(bytes, sizeof(bytes)), kSmcRamEnd);
}

AmdR600SmcStatus AmdR600SmcTables::read_soft(uint32_t offset, uint32_t* value) {
  if (!present_) [[unlikely]] return AmdR600SmcStatus::NoSmc;
  if ((offset & 3) != 0) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  if (offset > kSmcRamEnd - kSmcSoftRegisters - 4) [[unlikely]] return AmdR600SmcStatus::BadAddress;
  uint8_t bytes[4] = {};
  const AmdR600SmcStatus status = smc_.read_ram(kSmcSoftRegisters + offset, ArrayView<uint8_t>(bytes, sizeof(bytes)), kSmcRamEnd);
  if (status != AmdR600SmcStatus::Ok) [[unlikely]] return status;
  *value = uint32_t{bytes[0]} << 24 | uint32_t{bytes[1]} << 16 | uint32_t{bytes[2]} << 8 | bytes[3];
  return AmdR600SmcStatus::Ok;
}

AmdR600SmcStatus AmdR600SmcTables::write_response_times(const AmdR600SmcResponseTimes& times) {
  AmdR600SmcStatus status = write_soft(smc_soft::kVoltageDelay, times.voltage_delay);
  if (status == AmdR600SmcStatus::Ok) status = write_soft(smc_soft::kBackBiasDelay, times.backbias_delay);
  if (status == AmdR600SmcStatus::Ok) status = write_soft(smc_soft::kAcpiDelay, times.acpi_delay);
  if (status == AmdR600SmcStatus::Ok) status = write_soft(smc_soft::kMclkChangeTimeout, times.mclk_change_timeout);
  return status;
}

}  // namespace hardware::amd_r600
