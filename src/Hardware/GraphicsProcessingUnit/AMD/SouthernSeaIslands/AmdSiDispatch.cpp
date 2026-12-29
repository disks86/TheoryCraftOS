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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDispatch.hpp"

namespace hardware::amd_si {

namespace {

constexpr uint32_t kOpSetBase = 0x11;
constexpr uint32_t kOpDispatchDirect = 0x15;
constexpr uint32_t kOpDispatchIndirect = 0x16;
constexpr uint32_t kSetBaseIndirectIndex = 1;   // 11.4 / 11.5: base index 1 is the draw / dispatch argument buffer
constexpr uint32_t kMaxBlock = 0xFFFF;          // NUM_THREAD_FULL / NUM_THREAD_PARTIAL are 16 bits

// Words each part takes, so that nothing is written unless all of it fits.
constexpr uint32_t kStateWords = 4 + 4 + 3 + 3 + 8;   // PGM_LO/HI, RSRC1/2, RESOURCE_LIMITS, TMPRING_SIZE, START + NUM_THREAD
uint32_t state_words(uint32_t user_data) { return kStateWords + (user_data != 0 ? 2 + user_data : 0); }
uint32_t preamble_words(Generation generation) { return generation == Generation::Gfx7 ? 4 + 4 + 4 : 4 + 3; }

uint64_t address_limit(Generation generation) {
  return generation == Generation::Gfx7 ? kGfx7PacketAddressLimit : kGfx6PacketAddressLimit;
}

bool fits(const AmdSiPm4Writer& writer, uint32_t words) { return writer.ok() && writer.remaining() >= words; }

}  // namespace

const char* dispatch_status_name(DispatchStatus status) {
  switch (status) {
    case DispatchStatus::Ok: return "ok";
    case DispatchStatus::BadProgram: return "bad program";
    case DispatchStatus::BadGrid: return "bad grid";
    case DispatchStatus::RegallocLimit: return "group above 256 threads on asynchronous compute";
    case DispatchStatus::BadIndirect: return "bad indirect arguments";
    case DispatchStatus::NoRoom: return "no room";
    case DispatchStatus::WrongRing: return "wrong ring";
    case DispatchStatus::NotRunning: return "not running";
    case DispatchStatus::RingFull: return "ring full";
  }
  return "?";
}

bool has_regalloc_hang(Chip chip) {
  // Section 16: GFX6, Bonaire and Kabini (Mullins is the Kabini family's second chip: status file).
  const ChipInfo& info = chip_info(chip);
  return info.generation == Generation::Gfx6 || chip == Chip::Bonaire || chip == Chip::Kabini || chip == Chip::Mullins;
}

DispatchStatus check_grid(Chip chip, const ComputeGrid& grid, bool async) {
  uint64_t threads = 1;
  bool bad = false;
  for (uint32_t d = 0; d < 3; ++d) {
    const uint32_t block = grid.block[d];
    bad |= grid.groups[d] == 0;
    bad |= uint32_t(block - 1) >= kMaxBlock;       // 1 to 65535
    bad |= grid.last_block[d] > block;
    threads *= block;
  }
  if (bad || threads > kMaxWorkgroupThreads || (grid.initiator & ~kDispatchCallerBits) != 0) [[unlikely]] return DispatchStatus::BadGrid;
  if (async && threads > kRegallocHangGroupLimit && has_regalloc_hang(chip)) [[unlikely]] return DispatchStatus::RegallocLimit;
  return DispatchStatus::Ok;
}

uint32_t static_thread_mgmt(const GfxConfig& config, uint32_t se) {
  if (se >= kMaxShaderEngines) [[unlikely]] return 0;
  return (config.active_cus[se][0] & 0xFFFF) | (config.active_cus[se][1] & 0xFFFF) << 16;
}

DispatchStatus write_compute_preamble(AmdSiPm4Writer& writer, Chip chip, const GfxConfig& config, uint64_t border_color_base) {
  const Generation generation = writer.generation();
  if ((border_color_base & 0xFF) != 0 || border_color_base >= address_limit(generation) || chip_info(chip).generation != generation)
      [[unlikely]] {
    return DispatchStatus::BadProgram;
  }
  if (!fits(writer, preamble_words(generation))) [[unlikely]] return DispatchStatus::NoRoom;
  const uint32_t engines = chip_info(chip).geometry.shader_engines;
  uint32_t masks[4] = {};
  for (uint32_t se = 0; se < 4; ++se) masks[se] = se < engines ? static_thread_mgmt(config, se) : 0;
  writer.set_registers(RegisterRange::Sh, kComputeStaticThreadMgmtSe0, ArrayView<const uint32_t>(masks, 2));
  if (generation == Generation::Gfx7) {
    writer.set_registers(RegisterRange::Sh, kComputeStaticThreadMgmtSe2, ArrayView<const uint32_t>(masks + 2, 2));
    const uint32_t base[2] = {static_cast<uint32_t>(border_color_base >> 8), static_cast<uint32_t>(border_color_base >> 40) & 0xFF};
    writer.set_registers(RegisterRange::Uconfig, kTaCsBcBaseAddrGfx7, ArrayView<const uint32_t>(base, 2));
  } else {
    writer.set_register(RegisterRange::Config, kTaCsBcBaseAddrGfx6, static_cast<uint32_t>(border_color_base >> 8));
  }
  return writer.ok() ? DispatchStatus::Ok : DispatchStatus::NoRoom;
}

DispatchStatus write_compute_state(AmdSiPm4Writer& writer, Chip chip, const ComputeProgram& program, const ComputeGrid& grid,
                                   DispatchRing ring, bool async) {
  const Generation generation = writer.generation();
  if (chip_info(chip).generation != generation || (ring == DispatchRing::ComputeQueue && generation != Generation::Gfx7)) [[unlikely]] {
    return DispatchStatus::WrongRing;
  }
  if ((program.code_address & 0xFF) != 0 || program.code_address >= address_limit(generation) ||
      program.user_data_count > kComputeUserDataCount || program.user_data_count < rsrc2_user_sgprs(program.rsrc2)) [[unlikely]] {
    return DispatchStatus::BadProgram;
  }
  const DispatchStatus grid_status = check_grid(chip, grid, async);
  if (grid_status != DispatchStatus::Ok) [[unlikely]] return grid_status;
  if (!fits(writer, state_words(program.user_data_count))) [[unlikely]] return DispatchStatus::NoRoom;

  const uint32_t pgm[2] = {static_cast<uint32_t>(program.code_address >> 8), static_cast<uint32_t>(program.code_address >> 40) & 0xFF};
  writer.set_registers(RegisterRange::Sh, kComputePgmLo, ArrayView<const uint32_t>(pgm, 2));
  const uint32_t rsrc[2] = {program.rsrc1, program.rsrc2};
  writer.set_registers(RegisterRange::Sh, kComputePgmRsrc1, ArrayView<const uint32_t>(rsrc, 2));
  writer.set_register(RegisterRange::Sh, kComputeResourceLimits, program.resource_limits);
  writer.set_register(RegisterRange::Sh, kComputeTmpringSize, program.tmpring_size);
  if (program.user_data_count != 0) {
    writer.set_registers(RegisterRange::Sh, kComputeUserData0, ArrayView<const uint32_t>(program.user_data, program.user_data_count));
  }
  // START_X/Y/Z and NUM_THREAD_X/Y/Z are consecutive: one packet.
  uint32_t grid_words[6];
  for (uint32_t d = 0; d < 3; ++d) {
    const uint32_t partial = grid.last_block[d] != 0 ? grid.last_block[d] : grid.block[d];
    grid_words[d] = grid.start[d];
    grid_words[3 + d] = grid.block[d] | partial << 16;
  }
  writer.set_registers(RegisterRange::Sh, kComputeStartX, ArrayView<const uint32_t>(grid_words, 6));
  return writer.ok() ? DispatchStatus::Ok : DispatchStatus::NoRoom;
}

uint32_t dispatch_initiator(const ComputeGrid& grid) {
  const bool partial = (grid.last_block[0] | grid.last_block[1] | grid.last_block[2]) != 0;
  return kDispatchComputeShaderEn | (grid.initiator & kDispatchCallerBits) | (partial ? kDispatchPartialTgEn : 0u);
}

DispatchStatus write_dispatch_direct(AmdSiPm4Writer& writer, const ComputeGrid& grid) {
  if (grid.groups[0] == 0 || grid.groups[1] == 0 || grid.groups[2] == 0 || (grid.initiator & ~kDispatchCallerBits) != 0) [[unlikely]] {
    return DispatchStatus::BadGrid;
  }
  if (!fits(writer, 5)) [[unlikely]] return DispatchStatus::NoRoom;
  const uint32_t body[4] = {grid.groups[0], grid.groups[1], grid.groups[2], dispatch_initiator(grid)};
  writer.type3(kOpDispatchDirect, ArrayView<const uint32_t>(body, 4), true);
  return writer.ok() ? DispatchStatus::Ok : DispatchStatus::NoRoom;
}

DispatchStatus write_dispatch_indirect(AmdSiPm4Writer& writer, const ComputeGrid& grid, DispatchRing ring, uint64_t arguments) {
  const Generation generation = writer.generation();
  if (ring == DispatchRing::ComputeQueue && generation != Generation::Gfx7) [[unlikely]] return DispatchStatus::WrongRing;
  if ((grid.initiator & ~kDispatchCallerBits) != 0) [[unlikely]] return DispatchStatus::BadGrid;
  const uint64_t alignment = ring == DispatchRing::ComputeQueue ? kGfx7AsyncIndirectAlignment : 4;
  if ((arguments & (alignment - 1)) != 0 || arguments == 0 || arguments > address_limit(generation) - 12) [[unlikely]] {
    return DispatchStatus::BadIndirect;
  }
  const uint32_t initiator = dispatch_initiator(grid);
  const uint32_t low = static_cast<uint32_t>(arguments), high = static_cast<uint32_t>(arguments >> 32) & 0xFFFF;
  if (ring == DispatchRing::ComputeQueue) {
    if (!fits(writer, 4)) [[unlikely]] return DispatchStatus::NoRoom;
    const uint32_t body[3] = {low, high, initiator};
    writer.type3(kOpDispatchIndirect, ArrayView<const uint32_t>(body, 3), true);
  } else {
    if (!fits(writer, 4 + 3)) [[unlikely]] return DispatchStatus::NoRoom;
    const uint32_t base[3] = {kSetBaseIndirectIndex, low, high};
    writer.type3(kOpSetBase, ArrayView<const uint32_t>(base, 3));
    const uint32_t body[2] = {0, initiator};   // offset 0 from the base
    writer.type3(kOpDispatchIndirect, ArrayView<const uint32_t>(body, 2), true);
  }
  return writer.ok() ? DispatchStatus::Ok : DispatchStatus::NoRoom;
}

}  // namespace hardware::amd_si
