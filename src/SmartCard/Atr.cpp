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
#include "SmartCard/Atr.hpp"

namespace smartcard {

namespace {
// ISO 7816-3 table 7 (Fi, f max in kHz) and table 8 (Di); 0: reserved.
constexpr uint16_t kFi[16] = {372, 372, 558, 744, 1116, 1488, 1860, 0, 0, 512, 768, 1024, 1536, 2048, 0, 0};
constexpr uint16_t kFmax[16] = {4000, 5000, 6000, 8000, 12000, 16000, 20000, 0, 0, 5000, 7500, 10000, 15000, 20000, 0, 0};
constexpr uint8_t kDi[16] = {0, 1, 2, 4, 8, 16, 32, 64, 12, 20, 0, 0, 0, 0, 0, 0};
}  // namespace

uint32_t fi_value(uint8_t fi_index) { return kFi[fi_index & 15]; }
uint32_t fi_max_clock_khz(uint8_t fi_index) { return kFmax[fi_index & 15]; }
uint32_t di_value(uint8_t di_index) { return kDi[di_index & 15]; }

uint32_t baud_rate(uint8_t ta1, uint32_t clock_khz) {
  const uint32_t f = fi_value(ta1 >> 4), d = di_value(ta1 & 15);
  if (f == 0 || d == 0) [[unlikely]] return 0;
  return static_cast<uint32_t>(uint64_t{clock_khz} * 1000 * d / f);
}

bool parse_atr(ConstByteView bytes, Atr* out) {
  *out = Atr();
  if (bytes.size() < 2 || bytes.size() > kMaxAtr) [[unlikely]] return false;
  const uint8_t ts = bytes[0];
  if (ts != 0x3B && ts != 0x3F) [[unlikely]] return false;
  out->inverse_convention = ts == 0x3F;
  uint64_t pos = 1;
  uint8_t y = bytes[pos] >> 4;
  const uint8_t k = bytes[pos] & 15;
  ++pos;
  uint32_t group = 1;
  uint8_t previous_t = 0;
  bool t1_done = false, t15_done = false, need_tck = false, td1_seen = false;
  for (;;) {
    uint8_t ta = 0, tb = 0, tc = 0, td = 0;
    const bool has_a = y & 1, has_b = y & 2, has_c = y & 4, has_d = y & 8;
    if (has_a && !bytes.try_get(pos++, &ta)) [[unlikely]] return false;
    if (has_b && !bytes.try_get(pos++, &tb)) [[unlikely]] return false;
    if (has_c && !bytes.try_get(pos++, &tc)) [[unlikely]] return false;
    if (has_d && !bytes.try_get(pos++, &td)) [[unlikely]] return false;
    if (group == 1) {
      if (has_a) out->ta1 = ta, out->ta1_present = true;
      if (has_c) out->extra_guard_time = tc;
    } else if (group == 2) {
      if (has_a) {
        out->specific_mode = true;
        out->specific_protocol = ta & 15;
        out->can_change_mode = (ta & 0x80) == 0;
        out->implicit_parameters = (ta & 0x10) != 0;
      }
      if (has_c) {
        if (tc == 0) [[unlikely]] return false;   // (WI 0 is reserved)
        out->wi = tc;
      }
    } else if (previous_t == 1 && !t1_done) {
      t1_done = true;
      if (has_a) {
        if (ta == 0 || ta == 0xFF) [[unlikely]] return false;
        out->ifsc = ta;
      }
      if (has_b) {
        if ((tb >> 4) > 9) [[unlikely]] return false;   // (BWI 10..15 are reserved)
        out->bwi = tb >> 4, out->cwi = tb & 15;
      }
      if (has_c) out->crc = (tc & 1) != 0;
    } else if (previous_t == 15 && !t15_done) {
      t15_done = true;
      if (has_a) out->clock_stop = ta >> 6, out->class_indicator = ta & 0x3F;
    }
    if (!has_d) break;
    const uint8_t t = td & 15;
    if (group == 1) {
      td1_seen = true;
      if (t > 1) [[unlikely]] return false;      // (the first offer is T=0 or T=1)
      out->first_protocol = t;
    }
    if (t == 0) out->protocols |= kProtocolT0;
    else if (t == 1) out->protocols |= kProtocolT1;
    else if (t == 15) out->t15_present = true;
    need_tck |= t != 0;
    previous_t = t;
    y = td >> 4;
    ++group;
  }
  if (!td1_seen) out->protocols = kProtocolT0, out->first_protocol = 0;
  if (out->specific_mode) {
    if (out->specific_protocol > 1) [[unlikely]] return false;
    out->protocols |= out->specific_protocol == 1 ? kProtocolT1 : kProtocolT0;
  }
  if (pos > bytes.size() || k > bytes.size() - pos) [[unlikely]] return false;
  out->historical_offset = static_cast<uint8_t>(pos);
  out->historical_length = k;
  pos += k;
  if (need_tck) {
    if (pos + 1 != bytes.size()) [[unlikely]] return false;
    uint8_t check = 0;
    for (uint64_t i = 1; i < bytes.size(); ++i) check ^= bytes[i];
    if (check != 0) [[unlikely]] return false;
    out->tck_present = true;
  } else if (pos != bytes.size()) {
    // A card offering only T=0 has no TCK; some send one all the same. One byte more is taken as that, anything else is not an ATR.
    if (pos + 1 != bytes.size()) [[unlikely]] return false;
    out->tck_present = true;
  }
  if (fi_value(out->ta1 >> 4) == 0 || di_value(out->ta1 & 15) == 0) [[unlikely]] {
    // Reserved Fi or Di: the card cannot be run at them; the defaults stay (7816-3 8.3: the interface device may then reject the card,
    // or use Fd/Dd, which it always may).
    out->ta1 = 0x11;
    out->ta1_present = false;
  }
  out->length = static_cast<uint8_t>(bytes.size());
  for (uint64_t i = 0; i < bytes.size(); ++i) out->bytes[i] = bytes[i];
  return true;
}

uint32_t build_pps_request(uint8_t protocol, uint8_t ta1, ByteView out) {
  if (out.size() < 4 || protocol > 1) [[unlikely]] return 0;
  uint32_t n = 0;
  out[n++] = 0xFF;
  const bool pps1 = ta1 != 0x11;
  out[n++] = static_cast<uint8_t>((pps1 ? 0x10 : 0) | protocol);
  if (pps1) out[n++] = ta1;
  uint8_t pck = 0;
  for (uint32_t i = 0; i < n; ++i) pck ^= out[i];
  out[n++] = pck;
  return n;
}

bool check_pps_response(ConstByteView request, ConstByteView response, uint8_t* accepted_ta1) {
  // ISO 7816-3 9.3: PPSS echoed; PPS0 bits 4-1 echoed; PPS1 either echoed or absent (then Fd/Dd); PPS2/PPS3 absent here; PCK checks.
  if (request.size() < 3 || response.size() < 3 || response.size() > 6) [[unlikely]] return false;
  if (response[0] != 0xFF || (response[1] & 15) != (request[1] & 15)) [[unlikely]] return false;
  uint8_t check = 0;
  for (uint8_t b : response) check ^= b;
  if (check != 0) [[unlikely]] return false;
  const bool pps1 = (response[1] & 0x10) != 0;
  if ((response[1] & 0x60) != 0) [[unlikely]] return false;   // (PPS2/PPS3 were not asked for)
  const uint64_t expected = 3 + (pps1 ? 1 : 0);
  if (response.size() != expected) [[unlikely]] return false;
  if (pps1) {
    if ((request[1] & 0x10) == 0 || response[2] != request[2]) [[unlikely]] return false;
    *accepted_ta1 = response[2];
  } else {
    *accepted_ta1 = 0x11;
  }
  return true;
}

}  // namespace smartcard
