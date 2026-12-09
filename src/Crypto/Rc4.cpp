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

#include "Crypto/Rc4.hpp"

namespace crypto {

bool Rc4::set_key(ConstByteView key) {
  keyed_ = false;
  if (key.empty() || key.size() > 256) [[unlikely]] return false;
  for (uint32_t k = 0; k < 256; ++k) s_[k] = static_cast<uint8_t>(k);
  uint8_t j = 0;
  const uint64_t n = key.size();
  uint64_t at = 0;
  for (uint32_t k = 0; k < 256; ++k) {
    j = static_cast<uint8_t>(j + s_[k] + key[at]);
    at = at + 1 == n ? 0 : at + 1;
    const uint8_t t = s_[k];
    s_[k] = s_[j];
    s_[j] = t;
  }
  i_ = j_ = 0;
  keyed_ = true;
  return true;
}

void Rc4::apply(ByteView data) {
  uint8_t i = i_, j = j_;
  for (uint8_t& b : data) {
    i = static_cast<uint8_t>(i + 1);
    j = static_cast<uint8_t>(j + s_[i]);
    const uint8_t t = s_[i];
    s_[i] = s_[j];
    s_[j] = t;
    b ^= s_[static_cast<uint8_t>(s_[i] + s_[j])];
  }
  i_ = i;
  j_ = j;
}

bool Rc4::apply(ConstByteView in, ByteView out) {
  if (in.size() != out.size()) [[unlikely]] return false;
  if (in.data() != out.data()) out.copy_from(in);
  apply(out);
  return true;
}

void Rc4::skip(uint64_t count) {
  uint8_t i = i_, j = j_;
  for (uint64_t k = 0; k < count; ++k) {
    i = static_cast<uint8_t>(i + 1);
    j = static_cast<uint8_t>(j + s_[i]);
    const uint8_t t = s_[i];
    s_[i] = s_[j];
    s_[j] = t;
  }
  i_ = i;
  j_ = j;
}

void Rc4::wipe() {
  volatile uint8_t* p = s_;
  for (uint32_t k = 0; k < 256; ++k) p[k] = 0;
  volatile uint8_t* q = &i_;
  *q = 0;
  q = &j_;
  *q = 0;
  keyed_ = false;
}

}  // namespace crypto
