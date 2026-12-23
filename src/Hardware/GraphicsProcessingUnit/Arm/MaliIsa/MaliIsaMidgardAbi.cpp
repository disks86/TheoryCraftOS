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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAbi.hpp"

namespace hardware::mali_isa::midgard::abi {

Optional<uint8_t> uniform_register(uint32_t uniform, uint32_t pushed) {
  if (pushed > kMaxUniforms || uniform >= pushed) [[unlikely]] return {};
  return static_cast<uint8_t>(kFirstUniformRegister - uniform);
}

uint32_t uniform_register_mask(uint32_t pushed) {
  if (pushed > kMaxUniforms) [[unlikely]] return 0;
  // r(24 - n) up to r23.
  const uint32_t all = (1u << kRegisterFileRegisters) - 1;
  return pushed == 0 ? 0 : all & ~((1u << (kRegisterFileRegisters - pushed)) - 1);
}

Optional<uint32_t> uniform_count_field(uint32_t push_words) {
  if (push_words > kMaxUniforms * 4) [[unlikely]] return {};
  return (push_words + 3) / 4;
}

uint32_t max_work_registers(uint32_t pushed) {
  if (pushed > kMaxUniforms) [[unlikely]] return 0;
  const uint32_t left = kRegisterFileRegisters - pushed;
  return left < kMaxWorkRegisters ? left : kMaxWorkRegisters;
}

Optional<uint32_t> work_register_count(uint32_t used, uint32_t pushed) {
  if (pushed > kMaxUniforms) [[unlikely]] return {};
  const uint32_t work = max_work_registers(pushed);
  const uint32_t work_mask = (1u << work) - 1;
  if ((used & ~(work_mask | uniform_register_mask(pushed))) != 0) [[unlikely]] return {};
  const uint32_t in_work = used & work_mask;
  uint32_t count = 0;
  for (uint32_t n = 0; n < work; ++n) count = ((in_work >> n) & 1) != 0 ? n + 1 : count;
  return count;
}

uint32_t thread_limit(uint32_t work_registers) {
  if (work_registers > 8) return 64;
  if (work_registers > 4) return 128;
  return 0;
}

Optional<uint16_t> writeout_argument(uint32_t render_target, uint32_t sample) {
  if (render_target > 255 || sample >= 255) [[unlikely]] return {};
  return static_cast<uint16_t>(render_target << 8 | sample);
}

bool special_selector_valid(uint8_t opcode, uint32_t selector) {
  switch (opcode) {
    case 0x9C:   // ld_special_32f
    case 0x9D:   // ld_special_16f
      return selector == special::kTileColour;
    case 0x9E:   // ld_special_32u
      return selector == special::kTileRaw || selector == special::kSampleMaskIn || selector == special::kSampleId;
    default:
      return false;
  }
}

}  // namespace hardware::mali_isa::midgard::abi
