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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"

namespace hardware::adreno_cs {

const char* init_error_name(InitError error) {
  static constexpr const char* kNames[] = {"none", "not in this generation", "too many protect entries", "no pipe aperture"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < 4 ? kNames[index] : "unknown";
}

uint32_t a5xx_ucode_workarounds(uint32_t chip_id) {
  const ChipId id = decode_chip_id(chip_id);
  // Chip IDs core.major.minor: A505 = 5.0.5, A506 = 5.0.6, A510 = 5.1.0, A530 = 5.3.0 (any patch level).
  if (id.core != 5) return 0;
  const bool a505_a506 = id.major == 0 && (id.minor == 5 || id.minor == 6);
  const bool a530 = id.major == 3 && id.minor == 0;
  if (a505_a506 || a530) return kA5xxWorkaroundsA530;
  return id.major == 1 && id.minor == 0 ? kA5xxWorkaroundTokenEndSync : 0;
}

void write_me_init(StreamWriter& writer, const MeInitParams& params) {
  switch (writer.generation()) {
    case Generation::A2xx: {
      uint32_t payload[18] = {kMeInitMaskA2xx, 0, 0};
      for (uint32_t i = 0; i < 8; ++i) payload[3 + i] = params.a2xx_context_shadow[i];
      payload[11] = params.a2xx_a225 ? 0x80000300u : 0x80000180u;
      payload[12] = 1;
      payload[15] = params.a2xx_protection ? kMeInitA2xxProtection : 0;
      writer.packet(op::kCpMeInit, ArrayView<const uint32_t>(payload, 18));
      if (params.a2xx_protection) writer.set_protected_mode(true);
      return;
    }
    case Generation::A3xx:
    case Generation::A4xx: {
      const uint32_t payload[17] = {kMeInitMaskA3xx, 0, 0, 0, 0x80, 0x100, 0x180, 0x6600, 0x150, 0x14e, 0x154, 1, 0, 0,
                                    params.a3xx_error_checking ? kMeInitErrorDetection : 0, 0, 0};
      writer.packet(op::kCpMeInit, ArrayView<const uint32_t>(payload, 17));
      return;
    }
    case Generation::A5xx:
    case Generation::A6xx: {
      const uint32_t workarounds = writer.generation() == Generation::A5xx ? a5xx_ucode_workarounds(params.chip_id) : 0;
      writer.packet(op::kCpMeInit, {kMeInitMaskA5xx, 3, kMeInitErrorDetection, 0, 0, workarounds, 0, 0});
      return;
    }
    case Generation::A7xx:
    case Generation::A8xx:
      writer.thread_control(kThreadConcurrentBinDisable);
      writer.packet(op::kCpMeInit, {kMeInitMaskA7xx | (params.no_dms ? kMeInitNoDms : 0u), 3, kMeInitErrorDetection, 2,
                                    static_cast<uint32_t>(params.power_up_list), static_cast<uint32_t>(params.power_up_list >> 32),
                                    kMeInitPowerUpListDynamic});
      return;
  }
}

// --- Protection ---

Optional<uint32_t> protect_entry_old(uint32_t first_register, uint32_t count) {
  if (count == 0 || (count & (count - 1)) != 0) [[unlikely]] return Optional<uint32_t>();
  const uint32_t log2 = static_cast<uint32_t>(__builtin_ctz(count));
  if (log2 > 31 || (first_register & (count - 1)) != 0 || first_register > (0xFFFFFu >> 2)) [[unlikely]] return Optional<uint32_t>();
  return 0x60000000u | (log2 << 24) | (first_register << 2);
}

Optional<uint32_t> protect_entry_new(uint32_t first_register, uint32_t count, bool block_reads) {
  if (first_register > 0x3FFFF || count == 0 || count > 0x2000) [[unlikely]] return Optional<uint32_t>();
  return first_register | ((count - 1) << 18) | (block_reads ? 0x80000000u : 0u);
}

InitError program_protect(driver::IRegisterSpace& registers, Generation generation, ArrayView<const uint32_t> table, IPipeAperture* pipes) {
  if (generation < Generation::A3xx) [[unlikely]] return InitError::NotInGeneration;
  const CpRegisters& cp = cp_registers(generation);
  if (table.size() > cp.protect_count) [[unlikely]] return InitError::TooManyEntries;
  if (generation <= Generation::A5xx) {
    registers.write32(reg_byte(cp.protect_cntl), kProtectCtrlOld);
    for (uint32_t i = 0; i < table.size(); ++i) registers.write32(reg_byte(cp.protect_base + i), table[i]);
    return InitError::None;
  }
  if (generation <= Generation::A7xx) {
    registers.write32(reg_byte(cp.protect_cntl), kProtectCntlA6xx);
    if (table.empty()) return InitError::None;
    for (uint32_t i = 0; i + 1 < table.size(); ++i) {
      if (table[i] != 0) registers.write32(reg_byte(cp.protect_base + i), table[i]);
    }
    registers.write32(reg_byte(cp.protect_base + cp.protect_count - 1u), table[table.size() - 1]);
    return InitError::None;
  }
  // A8xx
  if (!pipes) [[unlikely]] return InitError::NoPipeAperture;
  uint32_t last = 0;
  for (uint32_t i = 0; i < table.size(); ++i) {
    if (table[i] == 0) continue;
    registers.write32(reg_byte(cp.protect_base + i), table[i]);
    last = table[i];
  }
  for (const CpPipe pipe : {CpPipe::Br, CpPipe::Bv}) {
    pipes->select(pipe);
    registers.write32(reg_byte(cp.protect_cntl), kProtectCntlA8xxPipe);
    if (last != 0) registers.write32(reg_byte(cp.protect_pipe_base + cp.protect_pipe_count - 1u), last);
  }
  return InitError::None;
}

InitError program_apriv(driver::IRegisterSpace& registers, Generation generation, bool has_apriv, IPipeAperture* pipes,
                        ArrayView<const CpPipe> other_pipes) {
  if (!has_apriv) return InitError::None;
  if (generation < Generation::A6xx) [[unlikely]] return InitError::NotInGeneration;
  const CpRegisters& cp = cp_registers(generation);
  if (generation == Generation::A6xx) {
    registers.write32(reg_byte(cp.apriv_cntl), kAprivA6xx);
    return InitError::None;
  }
  if (generation == Generation::A7xx) {
    registers.write32(reg_byte(cp.apriv_cntl), kAprivBr);
    registers.write32(reg_byte(cp.bv_apriv_cntl), kAprivOtherPipe);
    registers.write32(reg_byte(cp.lpac_apriv_cntl), kAprivOtherPipe);
    return InitError::None;
  }
  if (!pipes) [[unlikely]] return InitError::NoPipeAperture;
  pipes->select(CpPipe::Br);
  registers.write32(reg_byte(cp.apriv_cntl), kAprivBr);
  for (const CpPipe pipe : other_pipes) {
    if (pipe == CpPipe::Br || pipe == CpPipe::Lpac) continue;
    pipes->select(pipe);
    registers.write32(reg_byte(cp.apriv_cntl), kAprivOtherPipe);
  }
  return InitError::None;
}

}  // namespace hardware::adreno_cs
