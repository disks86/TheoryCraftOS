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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipQuant.hpp"
#include "Emulation/SoftFloat.hpp"

namespace hardware::viv_vip {

namespace sf = emulation::softfloat;

const char* requant_error_name(RequantError error) {
  switch (error) {
    case RequantError::None: return "none";
    case RequantError::BadScale: return "scale is not a positive normal number";
    case RequantError::ShiftRange: return "requantisation shift does not fit 7 bits";
    case RequantError::BadVersion: return "NN version is neither 7 nor 8";
  }
  return "?";
}

uint32_t combined_scale_bits(uint32_t in_scale_bits, uint32_t weight_scale_bits, uint32_t out_scale_bits) {
  if (!positive_normal(in_scale_bits) || !positive_normal(weight_scale_bits) || !positive_normal(out_scale_bits)) [[unlikely]] return 0;
  sf::Env env;
  const uint64_t product = sf::mul(sf::Format::F32, in_scale_bits, weight_scale_bits, env);
  const uint32_t ratio = static_cast<uint32_t>(sf::div(sf::Format::F32, product, out_scale_bits, env));
  return positive_normal(ratio) ? ratio : 0;
}

RequantError requantisation(uint32_t scale_bits, uint32_t nn_version, bool float_post_mult, VivVipRequant* out) {
  if (nn_version != 7 && nn_version != 8) [[unlikely]] return RequantError::BadVersion;
  if (!positive_normal(scale_bits)) [[unlikely]] return RequantError::BadScale;
  const int32_t e = static_cast<int32_t>((scale_bits >> 23) & 0xFF);
  VivVipRequant r;
  int32_t shift = 0;
  if (nn_version == 7) {
    shift = (126 - e) + 16;
    r.multiplier = (scale_bits >> 8) & 0x7FFF;
  } else if (float_post_mult) {
    shift = e & 0x7F;
    r.multiplier = scale_bits & 0x7FFFFF;
  } else {
    shift = (126 - e) + 1;
    r.multiplier = scale_bits & 0x7FFFFF;
  }
  if (shift < 0 || shift > 0x7F) [[unlikely]] return RequantError::ShiftRange;
  r.shift = static_cast<uint32_t>(shift);
  if (out) *out = r;
  return RequantError::None;
}

}  // namespace hardware::viv_vip
