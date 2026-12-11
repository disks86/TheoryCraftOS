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
// The Answer-to-Reset of a contact card (ISO/IEC 7816-3:2006, section 8) and the protocol and parameters selection (PPS, section 9).
//
// parse_atr() reads TS, T0, the interface bytes TAi/TBi/TCi/TDi, the historical bytes and TCK (checked when any protocol other than
// T=0 is indicated) into an Atr: the protocols offered and the one offered first, the transmission factors Fi/Di of TA1 and their values, the
// extra guard time N (TC1), the T=0 waiting integer WI (TC2), the specific mode of TA2 (and whether it may be left by a warm reset and whether
// its parameters are implicit), the T=1 parameters of the first interface bytes for T=1 (IFSC from TA, BWI/CWI from TB, the error detection
// code from TC), and the clock stop and class indicator of T=15. The input is untrusted: any ATR that runs past its bytes, has more than
// the 33 bytes the standard allows, or a TCK that does not check, is refused.
//
// build_pps_request() and check_pps_response() are what a host sends and accepts when the reader leaves PPS to it (CCID: no "automatic PPS"
// in dwFeatures).
#pragma once
#include "SmartCard/SmartCardTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace smartcard {

struct Atr {
  uint8_t bytes[kMaxAtr] = {};
  uint8_t length = 0;
  bool inverse_convention = false;              // TS = 0x3F
  uint32_t protocols = 0;                       // SCARD_PROTOCOL_T0 / T1 bits offered (T=0 when no TD names a protocol)
  uint8_t first_protocol = 0;                   // the protocol offered first (0 or 1; 15 is never first)
  bool t15_present = false;
  uint8_t ta1 = 0x11;                           // Fi (high nibble) and Di (low nibble), 0x11 when absent
  bool ta1_present = false;
  uint8_t extra_guard_time = 0;                 // N of TC1
  uint8_t wi = 10;                              // T=0 waiting integer (TC2)
  bool specific_mode = false;                   // TA2 present: the card is in the specific mode of protocol `specific_protocol`
  uint8_t specific_protocol = 0;
  bool can_change_mode = false;                 // TA2 bit 8 is 0: a warm reset brings the negotiable mode
  bool implicit_parameters = false;             // TA2 bit 5: the parameters are not those of TA1
  uint8_t ifsc = 32;                            // T=1: TA of the first T=1 interface bytes (1..254)
  uint8_t bwi = 4, cwi = 13;                    // T=1: TB of the first T=1 interface bytes
  bool crc = false;                             // T=1: TC bit 1 (CRC instead of LRC)
  uint8_t clock_stop = 0;                       // T=15 TA bits 8-7 (0 none, 1 low, 2 high, 3 either)
  uint8_t class_indicator = 0;                  // T=15 TA bits 6-1 (0: absent; bit 1 class A 5 V, bit 2 class B 3 V, bit 3 class C 1.8 V)
  uint8_t historical_offset = 0, historical_length = 0;
  bool tck_present = false;

  ConstByteView view() const { return ConstByteView(bytes, length); }
  ConstByteView historical() const { return ConstByteView(bytes, length).subview(historical_offset, historical_length); }
};

// Parses an ATR (the bytes as the reader decoded them, TS first). False if it is not a valid one.
[[nodiscard]] bool parse_atr(ConstByteView bytes, Atr* out);

// Fi and Di (ISO 7816-3 tables 7 and 8) of the nibbles of TA1; 0 for reserved values. f_max_khz: the highest clock for Fi.
uint32_t fi_value(uint8_t fi_index);
uint32_t fi_max_clock_khz(uint8_t fi_index);
uint32_t di_value(uint8_t di_index);
// The bit rate (bits per second) a card clocked at `clock_khz` reaches with `ta1`.
uint32_t baud_rate(uint8_t ta1, uint32_t clock_khz);

// PPS request (PPSS, PPS0, PPS1 when ta1 is not the default, PCK) for `protocol` (0 or 1) into `out` (4 bytes at least); its length, or 0.
uint32_t build_pps_request(uint8_t protocol, uint8_t ta1, ByteView out);
// Whether `response` accepts `request`: the protocol echoed, PPS1 echoed (or absent: the card keeps Fd/Dd, *accepted_ta1 = 0x11), PCK right.
[[nodiscard]] bool check_pps_response(ConstByteView request, ConstByteView response, uint8_t* accepted_ta1);

}  // namespace smartcard
